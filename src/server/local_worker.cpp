#include "server/local_worker.hpp"
#include "server/trino_node.hpp"

#include "duckdb.h"
#include "httplib.hpp"
#include "exchange/direct_exchange_client.hpp"
#include "protocol/bigint_page.hpp"
#include "protocol/result_http.hpp"
#include "task/executor.hpp"
#include "task/scan_task.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace xduckdb::server {
namespace {

using namespace duckdb_httplib_openssl;
using task::ScanState;
constexpr std::size_t pending_task_limit = 128;
constexpr std::size_t http_threads = 8;
constexpr std::size_t max_blocking_requests = http_threads / 2;
constexpr std::size_t reserved_update_waiters = 1;
constexpr auto task_readback_interval = std::chrono::milliseconds(200);
using Clock = std::chrono::steady_clock;
using WallClock = std::chrono::system_clock;
using Nanoseconds = std::chrono::nanoseconds;

// Task 锁与长轮询共享等待额度，为无关 Task 和节点控制请求预留 HTTP 线程。
class RequestWaitSlot {
public:
    explicit RequestWaitSlot(std::atomic<std::size_t>& waiting, std::atomic<std::size_t>* update_waiters = nullptr)
        : waiting_(waiting), update_waiters_(update_waiters) {}

    bool acquire()
    {
        if (acquired_ != nullptr) {
            return true;
        }
        return reserve(waiting_, max_blocking_requests) ||
               (update_waiters_ != nullptr && reserve(*update_waiters_, reserved_update_waiters));
    }
    ~RequestWaitSlot()
    {
        if (acquired_ != nullptr) {
            --*acquired_;
        }
    }
    RequestWaitSlot(const RequestWaitSlot&) = delete;
    RequestWaitSlot& operator=(const RequestWaitSlot&) = delete;

private:
    bool reserve(std::atomic<std::size_t>& waiting, std::size_t limit)
    {
        auto count = waiting.load();
        while (count < limit) {
            if (waiting.compare_exchange_weak(count, count + 1)) {
                acquired_ = &waiting;
                return true;
            }
        }
        return false;
    }

    std::atomic<std::size_t>& waiting_;
    std::atomic<std::size_t>* update_waiters_;
    std::atomic<std::size_t>* acquired_ = nullptr;
};

std::unique_lock<std::mutex> lock_task(std::mutex& mutex, RequestWaitSlot& wait)
{
    std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
    if (!lock && wait.acquire()) {
        lock.lock();
    }
    return lock;
}

class TaskHttpRejections {
public:
    enum Reason { active_tasks, retained_tasks, unregistered_task, lock_wait, pending_tasks, stopping };

    TaskHttpRejections()
    {
        for (auto& count : counts_) std::atomic_init(&count, std::uint64_t{0});
    }

    void reject(Response& response, Reason reason)
    {
        counts_[reason].fetch_add(1, std::memory_order_relaxed);
        response.status = 503;
        response.set_header("X-XDuckDB-Unavailable-Reason", names_[reason]);
    }

    void send(Response& response) const
    {
        std::ostringstream body;
        body << R"({"task_http_503":{)";
        for (std::size_t index = 0; index < names_.size(); ++index) {
            if (index != 0) body << ',';
            body << std::quoted(names_[index]) << ':' << counts_[index].load(std::memory_order_relaxed);
        }
        body << "}}";
        response.set_content(body.str(), "application/json");
    }

private:
    static constexpr std::array names_{"active_task_limit", "retained_task_limit", "task_not_registered",
                                      "task_lock_wait_limit", "pending_task_limit", "worker_shutting_down"};
    std::array<std::atomic<std::uint64_t>, names_.size()> counts_;
};

bool terminal(ScanState state)
{
    return state == ScanState::finished || state == ScanState::canceled || state == ScanState::failed;
}

const char* state_name(ScanState state)
{
    switch (state) {
        case ScanState::waiting_for_input:
        case ScanState::running:
        case ScanState::ready_for_remote:
        case ScanState::waiting_for_remote:
        case ScanState::waiting_for_scan:
        case ScanState::blocked_on_output:
            return "RUNNING";
        case ScanState::draining:
            return "FLUSHING";
        case ScanState::finished:
            return "FINISHED";
        case ScanState::canceled:
            return "CANCELED";
        case ScanState::failed:
            return "FAILED";
    }
    throw std::logic_error("Unknown local task state");
}

std::size_t response_limit(const Request& request)
{
    if (!request.has_header("X-Trino-Max-Size")) {
        return protocol::result_buffer_bytes;
    }
    std::istringstream input(request.get_header_value("X-Trino-Max-Size"));
    double quantity;
    std::string unit;
    std::string extra;
    if (!(input >> quantity >> unit) || !(quantity > 0) || (input >> extra)) {
        throw std::invalid_argument("Invalid Trino result request size");
    }
    double multiplier;
    if (unit == "B") {
        multiplier = 1;
    } else if (unit == "kB" || unit == "KB") {
        multiplier = 1024;
    } else if (unit == "MB") {
        multiplier = 1024 * 1024;
    } else {
        throw std::invalid_argument("Unsupported Trino result request size unit");
    }
    return static_cast<std::size_t>(std::min(quantity * multiplier, double(protocol::result_buffer_bytes)));
}

void respond_state(const task::ScanTask& scan, Response& response)
{
    // 回放状态接口。完整 TaskInfo/TaskStatus 需要通过原版 Java codec 对照。
    response.set_content(std::string("{\"state\":\"") + state_name(scan.state()) + "\"}", "application/json");
}

std::string instant(WallClock::time_point time)
{
    const auto second = std::chrono::floor<std::chrono::seconds>(time);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(time - second);
    const auto timestamp = WallClock::to_time_t(second);
    std::tm utc{};
    gmtime_r(&timestamp, &utc);
    std::ostringstream value;
    value << std::put_time(&utc, "%FT%T") << '.' << std::setfill('0') << std::setw(3) << millis.count() << 'Z';
    return value.str();
}

std::optional<Nanoseconds> thread_cpu_time()
{
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) {
        return std::nullopt;
    }
    return std::chrono::seconds(time.tv_sec) + Nanoseconds(time.tv_nsec);
}

struct TaskWire {
    std::string id;
    std::uint64_t version = 0;
    std::uint64_t buffer_version = 0;
    WallClock::time_point created = WallClock::now();
    Clock::time_point admitted = Clock::now();
    std::optional<Clock::time_point> first_start;
    std::optional<Clock::time_point> end;
    Nanoseconds scheduled{0};
    Nanoseconds cpu{0};

    // 用同一时间锚点生成 Task 的 UTC 时间，持续时间用单调时钟计算。
    std::string timestamp(Clock::time_point time) const
    {
        return instant(created + std::chrono::duration_cast<WallClock::duration>(time - admitted));
    }
};

struct TaskReadback {
    std::string status;
    std::string info;
    std::uint64_t version;
    std::uint64_t scan_aggregation_splits;
    bool final_aggregation;
    std::size_t pipeline_joins;
    std::size_t pipeline_aggregations;
    bool join_aggregation;
    bool join_input_aggregation;

    static void set_engine_headers(Response& response, std::uint64_t splits, bool final, std::size_t joins,
                                   std::size_t aggregations, bool join_aggregation, bool join_input_aggregation)
    {
        response.set_header("X-XDuckDB-Scan-Aggregation-Splits", std::to_string(splits));
        response.set_header("X-XDuckDB-Final-Aggregation", final ? "true" : "false");
        response.set_header("X-XDuckDB-Pipeline-Joins", std::to_string(joins));
        response.set_header("X-XDuckDB-Pipeline-Aggregations", std::to_string(aggregations));
        response.set_header("X-XDuckDB-Join-Aggregation", join_aggregation ? "true" : "false");
        response.set_header("X-XDuckDB-Join-Input-Aggregation", join_input_aggregation ? "true" : "false");
    }

    void send(Response& response, bool status_only) const
    {
        set_engine_headers(response, scan_aggregation_splits, final_aggregation, pipeline_joins, pipeline_aggregations,
                           join_aggregation, join_input_aggregation);
        response.set_content(status_only ? status : info, "application/json");
    }
};

class Connection {
public:
    explicit Connection(duckdb_database database)
    {
        if (duckdb_connect(database, &handle) != DuckDBSuccess) {
            throw std::runtime_error("Could not open a DuckDB Task connection");
        }
    }
    ~Connection() { close(); }
    void close() { duckdb_disconnect(&handle); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    duckdb_connection handle = nullptr;
};

struct TaskEntry {
    TaskEntry(duckdb_database database, const std::string& catalog_id, const std::filesystem::path& warehouse,
              std::string_view request, std::string id, std::uint64_t buffer_version, std::int64_t instance,
              task::FetchRemote fetch, const std::string& s3_prefix, bool scan_aggregation, bool final_aggregation,
              bool join_pipeline, const TrinoNode* node, int port)
        : connection(database), scan(connection.handle, catalog_id, warehouse, request, protocol::result_buffer_bytes,
                                     id, std::move(fetch), s3_prefix, database, scan_aggregation, final_aggregation, join_pipeline),
          wire{std::move(id), 1, buffer_version}, instance_id(std::to_string(instance)),
          node_id(node ? std::string_view(node->id()) : std::string_view{}),
          worker_uri(node ? node->uri(port) : std::string{}) {}

    void changed()
    {
        if (terminal(scan.state()) && !ended()) {
            connection.close();
            wire.end = Clock::now();
            finished_at.store(wire.end->time_since_epoch().count());
        }
        ++wire.version;
        updated.notify_all();
    }

    bool ended() const { return finished_at.load() != 0; }

    TaskReadback make_readback() const;
    void publish_readback();

    Connection connection;
    task::ScanTask scan;
    TaskWire wire;
    std::string instance_id;
    const std::string_view node_id;
    const std::string worker_uri;
    Clock::time_point last_readback{};
    std::shared_ptr<const TaskReadback> readback;
    std::mutex mutex;
    std::condition_variable updated;
    std::atomic<Clock::duration::rep> finished_at{0};
    bool scheduled = false;
};

class TaskScheduler {
public:
    void stop()
    {
        // 首先拒绝新的计算作业，再回收所有可能唤醒计算的 I/O 作业。
        compute_.stop();
        exchange_.stop();
    }

    // 调用方持有 Task 锁，同一 Task 最多登记一个作业。
    void schedule(const std::shared_ptr<TaskEntry>& task, std::chrono::milliseconds delay = std::chrono::milliseconds(0))
    {
        const auto state = task->scan.state();
        if (task->scheduled || terminal(state) || state == ScanState::draining) {
            return;
        }
        const bool fetch = state == ScanState::ready_for_remote;
        (fetch ? exchange_ : compute_).submit([this, task, fetch] {
            std::unique_lock<std::mutex> lock(task->mutex);
            const auto current = task->scan.state();
            if (terminal(current) || current == ScanState::draining) {
                task->scheduled = false;
                return;
            }
            if (fetch) {
                task->scan.fetch_remote_page(lock);
            } else {
                const auto started = Clock::now();
                if (!task->wire.first_start) {
                    task->wire.first_start = started;
                }
                if (!task->node_id.empty() && started - task->last_readback >= task_readback_interval &&
                    std::atomic_load(&task->readback)->version != task->wire.version) {
                    task->publish_readback();
                }
                const auto cpu_start = thread_cpu_time();
                try {
                    task->scan.step();
                } catch (const std::exception&) {
                    // ScanTask 先释放资源，再切换为 FAILED。
                }
                const auto cpu_end = thread_cpu_time();
                task->wire.scheduled += std::chrono::duration_cast<Nanoseconds>(Clock::now() - started);
                if (cpu_start && cpu_end && *cpu_end >= *cpu_start) {
                    task->wire.cpu += *cpu_end - *cpu_start;
                }
            }
            task->scheduled = false;
            task->changed();
            const auto next = task->scan.state();
            if (!task->node_id.empty() && (task->ended() || next == ScanState::draining ||
                                         next == ScanState::blocked_on_output)) {
                task->publish_readback();
            }
            if (next == ScanState::running || next == ScanState::ready_for_remote) {
                schedule(task);
            } else if (next == ScanState::waiting_for_remote) {
                schedule(task, std::chrono::milliseconds(25));
            } else if (next == ScanState::waiting_for_scan) {
                schedule(task, std::chrono::milliseconds(2));
            }
        }, delay);
        task->scheduled = true;
    }

private:
    task::Executor compute_{2};
    task::Executor exchange_{4};
};

std::string task_status(const task::ScanTask& scan, const TaskWire& wire, std::string_view node,
                        std::string_view worker_uri, std::string_view instance)
{
    std::ostringstream json;
    json << "{\"taskId\":\"" << wire.id << "\",\"taskInstanceId\":" << instance
         << ",\"version\":" << wire.version << ",\"state\":\"" << state_name(scan.state())
         << "\",\"self\":\"" << worker_uri << "/v1/task/" << wire.id
         << "\",\"nodeId\":\"" << node << "\",\"speculative\":false,\"failures\":";
    if (scan.numeric_overflow()) {
        json << R"([{"type":"XDuckDBNumericOverflow","message":"Numeric value out of range","suppressed":[],"stack":[],)"
                R"("errorCode":{"code":19,"name":"NUMERIC_VALUE_OUT_OF_RANGE","type":"USER_ERROR"}}])";
    } else if (scan.division_by_zero()) {
        json << R"([{"type":"XDuckDBDivisionByZero","message":"Division by zero","suppressed":[],"stack":[],)"
                R"("errorCode":{"code":8,"name":"DIVISION_BY_ZERO","type":"USER_ERROR"}}])";
    } else if (!scan.exchange_timeout().empty()) {
        json << R"([{"type":"XDuckDBExchangeTimeout","message":)" << std::quoted(scan.exchange_timeout())
             << R"(,"suppressed":[],"stack":[],"errorCode":{"code":65540,"name":"PAGE_TRANSPORT_TIMEOUT","type":"INTERNAL_ERROR"}}])";
    } else if (!scan.resource_failure().empty()) {
        // 消息由执行器的固定资源错误产生，不包含输入数据或存储地址。
        json << R"([{"type":"XDuckDBResourceLimit","message":)" << std::quoted(scan.resource_failure())
             << R"(,"suppressed":[],"stack":[],"errorCode":{"code":131079,"name":"EXCEEDED_LOCAL_MEMORY_LIMIT","type":"INSUFFICIENT_RESOURCES"}}])";
    } else if (scan.state() == ScanState::failed) {
        json << R"([{"type":"XDuckDBScanFailure","message":"Native Iceberg scan failed","suppressed":[],"stack":[]}])";
    } else {
        json << "[]";
    }
    // 和缓冲区满一样，通知 Coordinator 推进下游 Task 的调度与封口。
    const bool output_blocked = scan.state() == ScanState::blocked_on_output ||
                                (scan.state() == ScanState::draining && scan.can_add_buffers());
    json << R"(,"queuedPartitionedDrivers":0,"runningPartitionedDrivers":0,"outputBufferStatus":{"outputBuffersVersion":)"
         << wire.buffer_version << R"(,"overutilized":)"
         << (output_blocked ? "true" : "false")
         << R"(,"exchangeSinkInstanceHandleUpdateRequired":false},"outputDataSize":")" << scan.output_bytes()
         << R"(B","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","memoryReservation":"0B",)"
         << R"("peakMemoryReservation":"0B","revocableMemoryReservation":"0B","fullGcCount":0,"fullGcTime":"0s",)"
         << R"("dynamicFiltersVersion":0,"queuedPartitionedSplitsWeight":0,"runningPartitionedSplitsWeight":0})";
    return json.str();
}

std::string task_info(const task::ScanTask& scan, const TaskWire& wire, std::string_view status)
{
    const auto heartbeat = instant(WallClock::now());
    const auto state = scan.state();
    const bool done = terminal(state);
    const bool can_add_buffers = scan.can_add_buffers();
    const char* buffer_state = can_add_buffers ? "OPEN" : "NO_MORE_BUFFERS";
    if (state == ScanState::draining) {
        buffer_state = can_add_buffers ? "NO_MORE_PAGES" : "FLUSHING";
    } else if (state == ScanState::finished) {
        buffer_state = "FINISHED";
    } else if (state == ScanState::failed) {
        buffer_state = "FAILED";
    } else if (state == ScanState::canceled) {
        buffer_state = "ABORTED";
    }
    std::ostringstream json;
    json << "{\"taskStatus\":" << status << ",\"lastHeartbeat\":\"" << heartbeat
         << R"(","outputBuffers":{"type":")" << scan.output_buffer_type()
         << R"(","state":")" << buffer_state
         << R"(","canAddBuffers":)" << (can_add_buffers ? "true" : "false")
         << R"(,"canAddPages":)" << (!done && state != ScanState::draining ? "true" : "false")
         << R"(,"totalBufferedBytes":)" << scan.buffered_bytes() << ",\"totalRowsSent\":" << scan.output_rows()
         << "},\"noMoreSplits\":[";
    // Trino 的计划节点 ID 由数字构成。其余值只影响状态展示。
    if (scan.input_complete()) {
        const char* separator = "";
        for (const auto source : scan.sources()) {
            if (!source.empty() && source.find_first_not_of("0123456789") == std::string_view::npos) {
                json << separator << '"' << source << '"';
                separator = ",";
            }
        }
    }
    const auto stats_time = wire.end.value_or(Clock::now());
    const auto elapsed = std::chrono::duration_cast<Nanoseconds>(stats_time - wire.admitted);
    const auto queued = std::chrono::duration_cast<Nanoseconds>(wire.first_start.value_or(stats_time) - wire.admitted);
    json << "],\"stats\":{\"createTime\":\"" << instant(wire.created) << '"';
    if (wire.first_start) {
        json << ",\"firstStartTime\":\"" << wire.timestamp(*wire.first_start) << '"';
    }
    if (wire.end) {
        json << ",\"endTime\":\"" << wire.timestamp(*wire.end) << '"';
    }
    json << ",\"elapsedTime\":\"" << elapsed.count() << "ns\",\"queuedTime\":\"" << queued.count()
         << "ns\",\"totalScheduledTime\":\"" << wire.scheduled.count() << "ns\",\"totalCpuTime\":\"" << wire.cpu.count()
         << R"(ns","userMemoryReservation":"0B","peakUserMemoryReservation":"0B",)"
         << R"("revocableMemoryReservation":"0B","spilledDataSize":"0B",)"
         << R"("totalBlockedTime":"0s","blockedReasons":[],"physicalInputDataSize":"0B","physicalInputReadTime":"0s",)"
         << R"("internalNetworkInputDataSize":")" << scan.remote_bytes()
         << R"(B","processedInputDataSize":"0B","inputBlockedTime":"0s","outputDataSize":")"
         << scan.output_bytes() << "B\",\"outputPositions\":" << scan.output_rows()
         << R"(,"outputBlockedTime":"0s","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","fullGcTime":"0s",)"
         << R"("pipelines":[]},"needsPlan":false})";
    return json.str();
}

TaskReadback TaskEntry::make_readback() const
{
    auto status = task_status(scan, wire, node_id, worker_uri, instance_id);
    auto info = task_info(scan, wire, status);
    return {std::move(status), std::move(info), wire.version, scan.scan_aggregation_splits(),
            scan.final_aggregation_finished(), scan.pipeline_joins(), scan.pipeline_aggregations(),
            scan.join_aggregation_finished(), scan.join_input_aggregation_finished()};
}

void TaskEntry::publish_readback()
{
    std::atomic_store(&readback, std::make_shared<const TaskReadback>(make_readback()));
    last_readback = Clock::now();
}

void validate_task_id(std::string_view id)
{
    if (id.empty() || id.size() > 150 || id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz_-.") != std::string_view::npos) {
        throw std::invalid_argument("Invalid Trino task ID");
    }
}

void set_result_headers(Response& response, const std::string& instance, std::uint64_t token,
                        std::uint64_t next_token, bool complete, bool failed)
{
    response.set_header("X-Trino-Task-Instance-Id", instance);
    response.set_header("X-Trino-Page-Sequence-Id", std::to_string(token));
    response.set_header("X-Trino-Page-End-Sequence-Id", std::to_string(next_token));
    response.set_header("X-Trino-Buffer-Complete", complete ? "true" : "false");
    response.set_header("X-Trino-Task-Failed", failed ? "true" : "false");
}

std::optional<std::uint64_t> current_version(const Request& request)
{
    const auto value = request.get_header_value("X-Trino-Current-Version");
    if (value.empty()) {
        return std::nullopt;
    }
    std::uint64_t version = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, version);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        throw std::invalid_argument("Invalid Trino task version");
    }
    return version;
}

}

int serve_local(duckdb_database database, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix,
                std::uint64_t memory_bytes, std::size_t active_task_limit, std::size_t exchange_request_bytes,
                const ShutdownConfig& shutdown,
                bool scan_aggregation, bool final_aggregation, bool join_pipeline)
{
    if (scan_aggregation || final_aggregation || join_pipeline) {
        Connection connection(database);
        if (scan_aggregation) task::register_scan_aggregation_functions(connection.handle);
        if (final_aggregation || join_pipeline) engine::RemotePageStream::register_function(connection.handle);
        if (final_aggregation) task::FinalAggregationPlan::register_functions(connection.handle);
    }
    std::unique_ptr<Server> transport;
    if (node && node->uses_tls()) {
        const auto& tls = node->tls();
        transport = std::make_unique<SSLServer>(tls.certificate.c_str(), tls.private_key.c_str());
        if (!transport->is_valid()) {
            throw std::invalid_argument("Could not initialize the Worker TLS listener");
        }
    } else {
        transport = std::make_unique<Server>();
    }
    auto& server = *transport;
    server.set_payload_max_length(1024 * 1024);
    server.set_read_timeout(5);
    server.set_write_timeout(5);
    server.set_keep_alive_max_count(1);
    server.new_task_queue = [] { return new ThreadPool(http_threads, http_threads, 32); };
    TaskHttpRejections rejections;
    std::atomic<std::size_t> blocking_requests{0};
    std::unordered_map<std::string, std::shared_ptr<TaskEntry>> tasks;
    struct PendingTask {
        std::int64_t instance;
        Clock::time_point expires;
    };
    std::unordered_map<std::string, PendingTask> pending_tasks;
    std::mutex registry_mutex;
    std::atomic<bool> shutting_down{false};
    std::mt19937_64 random(std::random_device{}());
    const auto new_instance = [&] { return std::uniform_int_distribution<std::int64_t>(1)(random); };
    TaskScheduler scheduler;
    task::FetchRemote fetch;
    if (node) {
        fetch = [node, exchange_request_bytes](const protocol::RemoteSplit& split, std::uint64_t token,
                                              std::string_view instance) {
            return exchange::fetch_remote(*node, split, token, instance, exchange_request_bytes);
        };
    }
    const std::string route = node ? "/v1/task/:task" : "/v1/task/local";
    std::atomic<std::size_t> update_waiters{0};
    const auto task_id = [&](const Request& request) {
        return node ? request.path_params.at("task") : std::string("local");
    };
    const auto lookup = [&](const Request& request) -> std::shared_ptr<TaskEntry> {
        const auto id = task_id(request);
        const std::lock_guard<std::mutex> lock(registry_mutex);
        const auto task = tasks.find(id);
        return task == tasks.end() ? nullptr : task->second;
    };
    const auto respond = [&](TaskEntry& task, Response& response, bool status_only) {
        if (!node) {
            TaskReadback::set_engine_headers(response, task.scan.scan_aggregation_splits(),
                                             task.scan.final_aggregation_finished(), task.scan.pipeline_joins(),
                                             task.scan.pipeline_aggregations(),
                                             task.scan.join_aggregation_finished(), task.scan.join_input_aggregation_finished());
            respond_state(task.scan, response);
            return;
        }
        auto readback = std::atomic_load(&task.readback);
        if (readback->version != task.wire.version) {
            task.publish_readback();
            readback = std::atomic_load(&task.readback);
        }
        readback->send(response, status_only);
    };

    if (node) {
        server.Get("/v1/info", [&](const Request&, Response& response) {
            response.set_content(node->info(shutting_down.load()), "application/json");
        });
        server.Get("/v1/memory", [&](const Request&, Response& response) {
            // 公告共享 DuckDB 池的配置容量。查询和 Task 实时内存统计待接通。
            response.set_content(R"({"availableProcessors":1,"systemCpuLoad":0,"pool":{"maxBytes":)" +
                                 std::to_string(memory_bytes) + "," +
                                 R"("reservedBytes":0,"reservedRevocableBytes":0,"queryMemoryReservations":{},)"
                                 R"("queryMemoryAllocations":{},"taskMemoryReservations":{},"taskMemoryRevocableReservations":{}}})",
                                 "application/json");
        });
        server.Get("/v1/xduckdb/metrics", [&](const Request&, Response& response) {
            rejections.send(response);
        });
        server.set_logger([](const Request& request, const Response& response) {
            if (request.path.rfind("/v1/task/", 0) == 0 && response.status == 400) {
                std::cerr << "Trino rejected Task request: " + response.body + "\n";
            }
        });
        server.set_pre_routing_handler([&](const Request& request, Response& response) {
            if (request.path == "/v1/info" ||
                node->authenticate(request.get_header_value("X-Trino-Internal-Bearer"))) {
                return Server::HandlerResponse::Unhandled;
            }
            response.status = 401;
            return Server::HandlerResponse::Handled;
        });
    }
    server.set_exception_handler([](const Request&, Response& response, std::exception_ptr exception) {
        try {
            std::rethrow_exception(exception);
        } catch (const std::invalid_argument& error) {
            response.status = 400;
            response.set_content(error.what(), "text/plain");
        } catch (const std::out_of_range&) {
            response.status = 400;
            response.set_content("Invalid Trino result token", "text/plain");
        } catch (...) {
            response.status = 500;
            response.set_content("Task execution failed", "text/plain");
        }
    });
    server.Post(route, [&](const Request& request, Response& response) {
        const auto buffer_version = protocol::decode_output_buffers(request.body).version;
        const auto id = task_id(request);
        validate_task_id(id);
        std::shared_ptr<TaskEntry> task;
        bool created = false;
        {
            const std::lock_guard<std::mutex> registry_lock(registry_mutex);
            const auto existing = tasks.find(id);
            if (existing != tasks.end()) {
                task = existing->second;
            } else {
                if (shutting_down.load()) {
                    rejections.reject(response, TaskHttpRejections::stopping);
                    return;
                }
                std::size_t active = 0;
                const auto deadline = (Clock::now() - std::chrono::minutes(5)).time_since_epoch().count();
                for (auto it = tasks.begin(); it != tasks.end();) {
                    const auto finished_at = it->second->finished_at.load();
                    if (finished_at != 0 && finished_at < deadline) {
                        it = tasks.erase(it);
                    } else {
                        active += finished_at == 0;
                        ++it;
                    }
                }
                // 每次准入预留一份终态记录空间，活跃 Task 仍受独立上限约束。
                if (active >= active_task_limit || tasks.size() >= retained_task_limit) {
                    rejections.reject(response, active >= active_task_limit ? TaskHttpRejections::active_tasks
                                                                          : TaskHttpRejections::retained_tasks);
                    return;
                }
                const auto pending = pending_tasks.find(id);
                const auto instance = pending == pending_tasks.end() ? new_instance() : pending->second.instance;
                task = std::make_shared<TaskEntry>(database, catalog_id, warehouse, request.body, id, buffer_version,
                                                  instance, fetch, s3_prefix, scan_aggregation, final_aggregation,
                                                  join_pipeline, node, port);
                if (node) {
                    task->publish_readback();
                }
                if (pending != pending_tasks.end()) {
                    pending_tasks.erase(pending);
                }
                tasks.emplace(id, task);
                created = true;
            }
        }
        // 最终缓冲区登记推进广播 Task 的终态。轮询用完共享额度后仍允许一个更新等待。
        RequestWaitSlot wait{blocking_requests, &update_waiters};
        const auto lock = lock_task(task->mutex, wait);
        if (!lock) {
            rejections.reject(response, TaskHttpRejections::lock_wait);
            return;
        }
        if (!created && !task->ended()) {
            task->scan.update(request.body);
            task->wire.buffer_version = std::max(task->wire.buffer_version, buffer_version);
            task->changed();
        }
        scheduler.schedule(task);
        respond(*task, response, false);
    });
    const auto get_task = [&](const Request& request, Response& response, bool status_only) {
        const auto task = lookup(request);
        if (!task) {
            if (node) rejections.reject(response, TaskHttpRejections::unregistered_task);
            else response.status = 404;
            return;
        }
        RequestWaitSlot wait{blocking_requests};
        auto lock = node ? std::unique_lock<std::mutex>(task->mutex, std::try_to_lock)
                         : lock_task(task->mutex, wait);
        if (!lock) {
            if (node) {
                // 算子持锁期间继续返回已发布的状态。已有版本的轮询仍受共享等待额度约束。
                auto readback = std::atomic_load(&task->readback);
                const auto version = current_version(request);
                if (version && *version >= readback->version && wait.acquire()) {
                    std::this_thread::sleep_for(task_readback_interval);
                    readback = std::atomic_load(&task->readback);
                }
                readback->send(response, status_only);
            } else {
                rejections.reject(response, TaskHttpRejections::lock_wait);
            }
            return;
        }
        if (const auto version = current_version(request)) {
            const auto changed = [&] {
                return task->ended() || task->wire.version > *version;
            };
            if (!changed() && wait.acquire()) {
                task->updated.wait_for(lock, std::chrono::milliseconds(200), changed);
            }
        }
        respond(*task, response, status_only);
    };
    server.Get(route, [&](const Request& request, Response& response) {
        get_task(request, response, false);
    });
    server.Get(route + "/status", [&](const Request& request, Response& response) {
        get_task(request, response, true);
    });
    server.Get(route + "/results/:buffer/:token", [&](const Request& request, Response& response) {
        const auto maximum = response_limit(request);
        const auto buffer = protocol::page_token(request.path_params.at("buffer"));
        const auto token = protocol::page_token(request.path_params.at("token"));
        auto task = lookup(request);
        if (!task && node && token == 0 && buffer < protocol::max_output_partitions) {
            const auto id = task_id(request);
            validate_task_id(id);
            const std::lock_guard<std::mutex> lock(registry_mutex);
            const auto registered_task = tasks.find(id);
            if (registered_task != tasks.end()) {
                task = registered_task->second;
            } else {
                if (shutting_down.load()) {
                    rejections.reject(response, TaskHttpRejections::stopping);
                    return;
                }
                // Trino 484 可能先拉结果再提交 Task。首次空响应中的实例 ID 必须沿用。
                const auto now = Clock::now();
                for (auto it = pending_tasks.begin(); it != pending_tasks.end();) {
                    if (it->first != id && it->second.expires <= now) {
                        it = pending_tasks.erase(it);
                    } else {
                        ++it;
                    }
                }
                auto pending = pending_tasks.find(id);
                if (pending == pending_tasks.end()) {
                    if (pending_tasks.size() >= pending_task_limit) {
                        rejections.reject(response, TaskHttpRejections::pending_tasks);
                        return;
                    }
                    pending = pending_tasks.emplace(id, PendingTask{new_instance(), now}).first;
                }
                pending->second.expires = now + std::chrono::minutes(5);
                set_result_headers(response, std::to_string(pending->second.instance), token, token, false, false);
                response.status = 204;
                return;
            }
        }
        if (!task) {
            if (node) rejections.reject(response, TaskHttpRejections::unregistered_task);
            else response.status = 404;
            return;
        }
        if (buffer >= protocol::max_output_partitions) {
            response.status = 404;
            return;
        }
        RequestWaitSlot wait{blocking_requests};
        auto lock = lock_task(task->mutex, wait);
        if (!lock) {
            // 原版 Trino 的 Page 客户端只接受 200/204。忙时不前进 token，也不确认任何页。
            set_result_headers(response, task->instance_id, token, token, false, false);
            response.status = 204;
            return;
        }
        if (!task->scan.has_buffer(buffer)) {
            response.status = 404;
            return;
        }
        auto result = task->scan.results(buffer, token, maximum);
        if (task->scan.state() == ScanState::blocked_on_output) {
            scheduler.schedule(task);
        }
        if (result.pages.empty() && !result.complete && result.token == token && wait.acquire()) {
            task->updated.wait_for(lock, std::chrono::milliseconds(200), [&] {
                result = task->scan.results(buffer, token, maximum);
                return !result.pages.empty() || result.complete || task->ended();
            });
        }
        const auto state = task->scan.state();
        lock.unlock();
        set_result_headers(response, task->instance_id, result.token, result.next_token, result.complete,
                           state == ScanState::failed || state == ScanState::canceled);
        response.status = result.pages.empty() ? 204 : 200;
        if (!result.pages.empty()) {
            response.set_content(protocol::frame_serialized_pages(result.pages), "application/x-trino-pages");
        }
    });
    server.Get(route + "/results/:buffer/:token/acknowledge", [&](const Request& request, Response& response) {
        const auto task = lookup(request);
        if (!task) {
            response.status = 404;
            return;
        }
        const auto buffer = protocol::page_token(request.path_params.at("buffer"));
        RequestWaitSlot wait{blocking_requests};
        const auto lock = lock_task(task->mutex, wait);
        if (!lock) {
            rejections.reject(response, TaskHttpRejections::lock_wait);
            return;
        }
        if (buffer >= protocol::max_output_partitions || !task->scan.has_buffer(buffer)) {
            response.status = 404;
            return;
        }
        task->scan.acknowledge(buffer, protocol::page_token(request.path_params.at("token")));
        if (task->scan.state() == ScanState::blocked_on_output) {
            scheduler.schedule(task);
        }
        response.status = 200;
    });
    server.Delete(route + "/results/:buffer", [&](const Request& request, Response& response) {
        if (const auto task = lookup(request)) {
            const auto buffer = protocol::page_token(request.path_params.at("buffer"));
            // DELETE 204 确认关闭完成，原版 Trino 将其他状态视为失败。
            const std::lock_guard<std::mutex> lock(task->mutex);
            if (buffer >= protocol::max_output_partitions || !task->scan.has_buffer(buffer)) {
                response.status = 404;
                return;
            }
            task->scan.finish_results(buffer);
            if (task->scan.state() == ScanState::blocked_on_output) {
                scheduler.schedule(task);
            }
            task->changed();
        }
        response.status = 204;
    });
    server.Delete(route, [&](const Request& request, Response& response) {
        const auto task = lookup(request);
        if (!task) {
            response.status = 404;
            return;
        }
        RequestWaitSlot wait{blocking_requests};
        const auto lock = lock_task(task->mutex, wait);
        if (!lock) {
            rejections.reject(response, TaskHttpRejections::lock_wait);
            return;
        }
        task->scan.cancel();
        task->changed();
        respond(*task, response, false);
    });

    const auto host = node ? node->host() : "127.0.0.1";
    if (port == 0) {
        port = server.bind_to_any_port(host);
        if (port < 1) {
            return 1;
        }
    } else if (!server.bind_to_port(host, port)) {
        return 1;
    }
    std::atomic<bool> listener_exited{false};
    std::mutex cleanup_mutex;
    std::condition_variable cleanup;
    bool cleanup_finished = false;
    bool drain_timed_out = false;
    std::thread lifecycle([&] {
        auto announce_at = Clock::now();
        std::optional<Clock::time_point> drain_deadline;
        std::optional<Clock::time_point> stop_at;
        const timespec interval{0, 100'000'000};
        while (!listener_exited.load()) {
            const auto signal = sigtimedwait(&shutdown.signals, nullptr, &interval);
            const auto now = Clock::now();
            if (signal > 0 && !drain_deadline) {
                const std::lock_guard<std::mutex> lock(registry_mutex);
                shutting_down.store(true);
                drain_deadline = now + shutdown.drain_timeout;
            }
            if (drain_deadline && !stop_at) {
                const std::lock_guard<std::mutex> lock(registry_mutex);
                const bool drained = std::all_of(tasks.begin(), tasks.end(), [](const auto& entry) {
                    return entry.second->ended();
                });
                if (drained) {
                    // 留出 Coordinator 观察节点与最后一批 Task 终态的时间。
                    stop_at = now + (node ? shutdown.grace : std::chrono::seconds(0));
                } else if (now >= *drain_deadline) {
                    drain_timed_out = true;
                    stop_at = now;
                }
            }
            if (stop_at && now >= *stop_at) {
                if (drain_timed_out) {
                    std::cerr << "Worker shutdown timed out waiting for active tasks\n";
                }
                server.stop();
                std::unique_lock<std::mutex> lock(cleanup_mutex);
                // 挂起的 DuckDB 算子或网络请求不得让进程无限等候。
                if (!cleanup.wait_for(lock, std::chrono::seconds(10), [&] { return cleanup_finished; })) {
                    std::cerr << "Worker shutdown timed out releasing resources\n";
                    std::_Exit(1);
                }
                return;
            }
            if (node && now >= announce_at && !listener_exited.load()) {
                try {
                    if (!node->announce(port)) {
                        std::cerr << "Trino 484 rejected or did not receive the node announcement\n";
                    }
                } catch (const std::exception&) {
                    std::cerr << "Trino 484 node announcement failed\n";
                }
                announce_at = Clock::now() + std::chrono::seconds(5);
            }
        }
    });
    bool listened = false;
    std::exception_ptr listener_error;
    try {
        std::cout << port << std::endl;
        listened = server.listen_after_bind();
    } catch (...) {
        listener_error = std::current_exception();
        server.stop();
    }
    listener_exited.store(true);
    scheduler.stop();
    {
        const std::lock_guard<std::mutex> lock(registry_mutex);
        tasks.clear();
    }
    {
        const std::lock_guard<std::mutex> lock(cleanup_mutex);
        cleanup_finished = true;
    }
    cleanup.notify_one();
    lifecycle.join();
    if (listener_error) {
        std::rethrow_exception(listener_error);
    }
    return listened && !drain_timed_out ? 0 : 1;
}

}
