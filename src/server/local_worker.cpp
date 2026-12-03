#include "server/local_worker.hpp"
#include "server/trino_node.hpp"

#include "duckdb.h"
#include "httplib.hpp"
#include "protocol/bigint_page.hpp"
#include "task/executor.hpp"
#include "task/scan_task.hpp"
#include "yyjson.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <ctime>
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
constexpr std::size_t result_limit = 1024 * 1024;
constexpr std::size_t active_task_limit = 16;
constexpr std::size_t retained_task_limit = 4096;
constexpr std::size_t pending_task_limit = 128;
using Clock = std::chrono::steady_clock;

bool terminal(ScanState state)
{
    return state == ScanState::finished || state == ScanState::canceled || state == ScanState::failed;
}

const char* state_name(ScanState state)
{
    switch (state) {
        case ScanState::waiting_for_input:
        case ScanState::running:
        case ScanState::waiting_for_remote:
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
        return result_limit;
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
    return static_cast<std::size_t>(std::min(quantity * multiplier, double(result_limit)));
}

void respond_state(const task::ScanTask& scan, Response& response)
{
    // 回放状态接口。完整 TaskInfo/TaskStatus 需要通过原版 Java codec 对照。
    response.set_content(std::string("{\"state\":\"") + state_name(scan.state()) + "\"}", "application/json");
}

std::string instant()
{
    const auto timestamp = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&timestamp, &utc);
    std::ostringstream value;
    value << std::put_time(&utc, "%FT%TZ");
    return value.str();
}

struct TaskWire {
    std::string id;
    std::string created;
    std::uint64_t version = 0;
    std::uint64_t buffer_version = 0;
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
              task::FetchRemote fetch, const std::string& s3_prefix)
        : connection(database), scan(connection.handle, catalog_id, warehouse, request, result_limit, id, std::move(fetch), s3_prefix),
          wire{std::move(id), instant(), 1, buffer_version}, instance_id(std::to_string(instance)) {}

    void changed()
    {
        if (terminal(scan.state()) && !ended()) {
            connection.close();
            finished_at.store(Clock::now().time_since_epoch().count());
        }
        ++wire.version;
        updated.notify_all();
    }

    bool ended() const { return finished_at.load() != 0; }

    Connection connection;
    task::ScanTask scan;
    TaskWire wire;
    std::string instance_id;
    std::mutex mutex;
    std::condition_variable updated;
    std::atomic<Clock::duration::rep> finished_at{0};
    bool scheduled = false;
};

void schedule(task::Executor& executor, const std::shared_ptr<TaskEntry>& task,
              std::chrono::milliseconds delay = std::chrono::milliseconds(0))
{
    if (task->scheduled || terminal(task->scan.state()) || task->scan.state() == ScanState::draining) {
        return;
    }
    executor.submit([&executor, task] {
        const std::lock_guard<std::mutex> lock(task->mutex);
        task->scheduled = false;
        const auto state = task->scan.state();
        if (terminal(state) || state == ScanState::draining) {
            return;
        }
        try {
            task->scan.step();
        } catch (const std::exception&) {
            // ScanTask 先释放输入与结果缓冲，再切换为 FAILED。
        }
        task->changed();
        if (task->scan.state() == ScanState::running) {
            schedule(executor, task);
        } else if (task->scan.state() == ScanState::waiting_for_remote) {
            schedule(executor, task, std::chrono::milliseconds(25));
        }
    }, delay);
    task->scheduled = true;
}

std::string task_status(const task::ScanTask& scan, const TaskWire& wire, std::string_view node,
                        std::string_view worker_uri, std::string_view instance)
{
    std::ostringstream json;
    json << "{\"taskId\":\"" << wire.id << "\",\"taskInstanceId\":" << instance
         << ",\"version\":" << wire.version << ",\"state\":\"" << state_name(scan.state())
         << "\",\"self\":\"" << worker_uri << "/v1/task/" << wire.id
         << "\",\"nodeId\":\"" << node << "\",\"speculative\":false,\"failures\":";
    if (scan.numeric_overflow()) {
        json << R"([{"type":"XDuckDBNumericOverflow","message":"BIGINT sum overflow","suppressed":[],"stack":[],)"
                R"("errorCode":{"code":19,"name":"NUMERIC_VALUE_OUT_OF_RANGE","type":"USER_ERROR"}}])";
    } else if (scan.state() == ScanState::failed) {
        json << R"([{"type":"XDuckDBScanFailure","message":"Native Iceberg scan failed","suppressed":[],"stack":[]}])";
    } else {
        json << "[]";
    }
    json << R"(,"queuedPartitionedDrivers":0,"runningPartitionedDrivers":0,"outputBufferStatus":{"outputBuffersVersion":)"
         << wire.buffer_version << R"(,"overutilized":)"
         << (scan.state() == ScanState::blocked_on_output ? "true" : "false")
         << R"(,"exchangeSinkInstanceHandleUpdateRequired":false},"outputDataSize":")" << scan.output_bytes()
         << R"(B","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","memoryReservation":"0B",)"
         << R"("peakMemoryReservation":"0B","revocableMemoryReservation":"0B","fullGcCount":0,"fullGcTime":"0s",)"
         << R"("dynamicFiltersVersion":0,"queuedPartitionedSplitsWeight":0,"runningPartitionedSplitsWeight":0})";
    return json.str();
}

std::string task_info(const task::ScanTask& scan, const TaskWire& wire, std::string_view status)
{
    const auto heartbeat = instant();
    const auto state = scan.state();
    const bool done = terminal(state);
    const char* buffer_state = "NO_MORE_BUFFERS";
    if (state == ScanState::draining) {
        buffer_state = "FLUSHING";
    } else if (state == ScanState::finished) {
        buffer_state = "FINISHED";
    } else if (state == ScanState::failed) {
        buffer_state = "FAILED";
    } else if (state == ScanState::canceled) {
        buffer_state = "ABORTED";
    }
    std::ostringstream json;
    json << "{\"taskStatus\":" << status << ",\"lastHeartbeat\":\"" << heartbeat
         << R"(","outputBuffers":{"type":"PARTITIONED","state":")" << buffer_state
         << R"(","canAddBuffers":false,"canAddPages":)" << (!done && state != ScanState::draining ? "true" : "false")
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
    json << "],\"stats\":{\"createTime\":\"" << wire.created << '"';
    if (done) {
        json << ",\"endTime\":\"" << heartbeat << '"';
    }
    json << R"(,"elapsedTime":"0s","queuedTime":"0s","userMemoryReservation":"0B","peakUserMemoryReservation":"0B",)"
         << R"("revocableMemoryReservation":"0B","spilledDataSize":"0B","totalScheduledTime":"0s","totalCpuTime":"0s",)"
         << R"("totalBlockedTime":"0s","blockedReasons":[],"physicalInputDataSize":"0B","physicalInputReadTime":"0s",)"
         << R"("internalNetworkInputDataSize":")" << scan.remote_bytes()
         << R"(B","processedInputDataSize":"0B","inputBlockedTime":"0s","outputDataSize":")"
         << scan.output_bytes() << "B\",\"outputPositions\":" << scan.output_rows()
         << R"(,"outputBlockedTime":"0s","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","fullGcTime":"0s",)"
         << R"("pipelines":[]},"needsPlan":false})";
    return json.str();
}

std::uint64_t page_token(std::string_view source)
{
    std::uint64_t value = 0;
    const auto* end = source.data() + source.size();
    const auto converted = std::from_chars(source.data(), end, value);
    if (converted.ec != std::errc{} || converted.ptr != end || value > INT64_MAX) {
        throw std::invalid_argument("Invalid Trino result token");
    }
    return value;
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

std::optional<task::RemotePage> fetch_remote(const TrinoNode& node, const protocol::RemoteSplit& split,
                                          std::uint64_t token, std::string_view previous_instance)
{
    if (!node.allows_exchange(split.host, split.port)) {
        throw std::invalid_argument("RemoteSource endpoint is outside the configured exchange peers");
    }
    if (split.tls != node.uses_tls()) {
        throw std::invalid_argument("RemoteSource scheme differs from the configured transport");
    }
    Client producer(node.endpoint(split.host, split.port));
    if (node.uses_tls()) {
        producer.set_ca_cert_path(node.tls().ca);
        producer.enable_system_ca(false);
    }
    producer.set_connection_timeout(0, 250000);
    producer.set_read_timeout(1);
    producer.set_write_timeout(1);
    const auto path = "/v1/task/" + split.producer + "/results/" + std::to_string(split.buffer);
    const Headers headers{{"X-Trino-Internal-Bearer", node.token()}, {"X-Trino-Max-Size", "64kB"}};
    std::string body;
    bool oversized = false;
    const auto response = producer.Get(path + "/" + std::to_string(token), headers, [&](const char* data, std::size_t size) {
        constexpr auto limit = result_limit + 16;
        if (size > limit - body.size()) {
            oversized = true;
            return false;
        }
        body.append(data, size);
        return true;
    });
    if (oversized) {
        throw std::runtime_error("Trino RemoteSource response exceeds the byte limit");
    }
    if (!response && (response.error() == Error::SSLLoadingCerts || response.error() == Error::SSLServerVerification ||
                      response.error() == Error::SSLServerHostnameVerification)) {
        throw std::runtime_error("Trino RemoteSource TLS identity could not be verified");
    }
    if (!response || response->status == 503) {
        return std::nullopt;
    }
    if (response->status != 200 && response->status != 204) {
        throw std::runtime_error("Trino RemoteSource returned an unexpected HTTP status");
    }
    const auto instance = response->get_header_value("X-Trino-Task-Instance-Id");
    const auto current = page_token(response->get_header_value("X-Trino-Page-Sequence-Id"));
    const auto next = page_token(response->get_header_value("X-Trino-Page-End-Sequence-Id"));
    const auto complete = response->get_header_value("X-Trino-Buffer-Complete");
    const auto failed = response->get_header_value("X-Trino-Task-Failed");
    if (instance.empty() || (!previous_instance.empty() && previous_instance != instance) ||
        current != token || next < current || (complete != "true" && complete != "false") ||
        (failed != "true" && failed != "false")) {
        throw std::runtime_error("Invalid Trino RemoteSource response");
    }
    if (failed == "true") {
        const auto status = producer.Get("/v1/task/" + split.producer + "/status", headers);
        if (!status || status->status == 503) {
            return std::nullopt;
        }
        using namespace duckdb_yyjson;
        std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> info(
            yyjson_read(status->body.data(), status->body.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
        if (status->status == 200 && info) {
            const auto root = yyjson_doc_get_root(info.get());
            const auto task_instance = yyjson_obj_get(root, "taskInstanceId");
            const auto error = yyjson_obj_get(yyjson_arr_get_first(yyjson_obj_get(root, "failures")), "errorCode");
            if (yyjson_is_uint(task_instance) && std::to_string(yyjson_get_uint(task_instance)) == instance &&
                yyjson_equals_str(yyjson_obj_get(error, "name"), "NUMERIC_VALUE_OUT_OF_RANGE")) {
                throw std::overflow_error("Trino upstream BIGINT sum overflow");
            }
        }
        throw std::runtime_error("Trino RemoteSource producer failed");
    }
    std::vector<protocol::BigintPage> rows;
    if (response->status == 200) {
        if (response->get_header_value("Content-Type") != "application/x-trino-pages") {
            throw std::runtime_error("Invalid Trino RemoteSource page response");
        }
        rows = protocol::decode_bigint_column_pages(body);
    }
    if (next - current != rows.size() || (response->status == 200 && rows.empty()) ||
        (complete == "true" && !rows.empty())) {
        throw std::runtime_error("Trino RemoteSource token differs from the page count");
    }
    // 下一次 GET 隐式确认已消费的前缀。读到 EOS 后释放上游缓冲。
    if (complete == "true") {
        const auto closed = producer.Delete(path, headers);
        if (!closed || closed->status == 503) {
            return std::nullopt;
        }
        if (closed->status != 204) {
            throw std::runtime_error("Could not close completed Trino RemoteSource");
        }
    }
    return task::RemotePage{instance, next, complete == "true", std::move(rows), body.size()};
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
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix)
{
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
    server.new_task_queue = [] { return new ThreadPool(8, 8, 32); };
    std::unordered_map<std::string, std::shared_ptr<TaskEntry>> tasks;
    struct PendingTask {
        std::int64_t instance;
        Clock::time_point expires;
    };
    std::unordered_map<std::string, PendingTask> pending_tasks;
    std::mutex registry_mutex;
    std::condition_variable registered;
    std::mt19937_64 random(std::random_device{}());
    const auto new_instance = [&] { return std::uniform_int_distribution<std::int64_t>(1)(random); };
    task::Executor executor(2);
    task::FetchRemote fetch;
    if (node) {
        fetch = [node](const protocol::RemoteSplit& split, std::uint64_t token, std::string_view instance) {
            return fetch_remote(*node, split, token, instance);
        };
    }
    const std::string route = node ? "/v1/task/:task" : "/v1/task/local";
    const auto task_id = [&](const Request& request) {
        return node ? request.path_params.at("task") : std::string("local");
    };
    const auto lookup = [&](const Request& request, bool wait = false) -> std::shared_ptr<TaskEntry> {
        const auto id = task_id(request);
        std::unique_lock<std::mutex> lock(registry_mutex);
        if (node && wait) {
            registered.wait_for(lock, std::chrono::milliseconds(500), [&] { return tasks.count(id) != 0; });
        }
        const auto task = tasks.find(id);
        return task == tasks.end() ? nullptr : task->second;
    };
    const auto respond = [&](const TaskEntry& task, Response& response, bool status_only) {
        if (!node) {
            respond_state(task.scan, response);
            return;
        }
        auto status = task_status(task.scan, task.wire, node->id(), node->uri(port), task.instance_id);
        response.set_content(status_only ? std::move(status) : task_info(task.scan, task.wire, status), "application/json");
    };

    if (node) {
        server.Get("/v1/info", [&](const Request&, Response& response) {
            response.set_content(node->info(), "application/json");
        });
        server.Get("/v1/memory", [&](const Request&, Response& response) {
            // 本机协议验证使用 DuckDB 的固定内存预算，暂未接入实时资源统计。
            response.set_content(R"({"availableProcessors":1,"systemCpuLoad":0,"pool":{"maxBytes":268435456,)"
                                 R"("reservedBytes":0,"reservedRevocableBytes":0,"queryMemoryReservations":{},)"
                                 R"("queryMemoryAllocations":{},"taskMemoryReservations":{},"taskMemoryRevocableReservations":{}}})",
                                 "application/json");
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
                    response.status = 503;
                    return;
                }
                const auto pending = pending_tasks.find(id);
                const auto instance = pending == pending_tasks.end() ? new_instance() : pending->second.instance;
                task = std::make_shared<TaskEntry>(database, catalog_id, warehouse, request.body, id, buffer_version,
                                                  instance, fetch, s3_prefix);
                if (pending != pending_tasks.end()) {
                    pending_tasks.erase(pending);
                }
                tasks.emplace(id, task);
                created = true;
                registered.notify_all();
            }
        }
        const std::lock_guard<std::mutex> lock(task->mutex);
        if (!created && !task->ended()) {
            task->scan.update(request.body);
            task->wire.buffer_version = std::max(task->wire.buffer_version, buffer_version);
            task->changed();
        }
        schedule(executor, task);
        respond(*task, response, false);
    });
    const auto get_task = [&](const Request& request, Response& response, bool status_only) {
        const auto task = lookup(request, true);
        if (!task) {
            response.status = node ? 503 : 404;
            return;
        }
        std::unique_lock<std::mutex> lock(task->mutex);
        if (const auto version = current_version(request)) {
            task->updated.wait_for(lock, std::chrono::milliseconds(200), [&] {
                return task->ended() || task->wire.version > *version;
            });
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
        const auto buffer = page_token(request.path_params.at("buffer"));
        const auto token = page_token(request.path_params.at("token"));
        auto task = lookup(request);
        if (!task && node && token == 0 && buffer < protocol::max_output_partitions) {
            const auto id = task_id(request);
            validate_task_id(id);
            const std::lock_guard<std::mutex> lock(registry_mutex);
            const auto registered_task = tasks.find(id);
            if (registered_task != tasks.end()) {
                task = registered_task->second;
            } else {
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
                        response.status = 503;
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
            response.status = node ? 503 : 404;
            return;
        }
        std::unique_lock<std::mutex> lock(task->mutex);
        if (buffer >= protocol::max_output_partitions || !task->scan.has_buffer(buffer)) {
            response.status = 404;
            return;
        }
        auto result = task->scan.results(buffer, token, maximum);
        if (task->scan.state() == ScanState::blocked_on_output) {
            schedule(executor, task);
        }
        if (result.pages.empty() && !result.complete && result.token == token) {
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
        const auto buffer = page_token(request.path_params.at("buffer"));
        const std::lock_guard<std::mutex> lock(task->mutex);
        if (buffer >= protocol::max_output_partitions || !task->scan.has_buffer(buffer)) {
            response.status = 404;
            return;
        }
        task->scan.acknowledge(buffer, page_token(request.path_params.at("token")));
        if (task->scan.state() == ScanState::blocked_on_output) {
            schedule(executor, task);
        }
        response.status = 200;
    });
    server.Delete(route + "/results/:buffer", [&](const Request& request, Response& response) {
        if (const auto task = lookup(request)) {
            const auto buffer = page_token(request.path_params.at("buffer"));
            const std::lock_guard<std::mutex> lock(task->mutex);
            if (buffer >= protocol::max_output_partitions || !task->scan.has_buffer(buffer)) {
                response.status = 404;
                return;
            }
            task->scan.finish_results(buffer);
            if (task->scan.state() == ScanState::blocked_on_output) {
                schedule(executor, task);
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
        const std::lock_guard<std::mutex> lock(task->mutex);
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
    std::mutex announce_mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::thread announcer;
    if (node) {
        announcer = std::thread([&] {
            std::unique_lock<std::mutex> lock(announce_mutex);
            do {
                lock.unlock();
                try {
                    if (!node->announce(port)) {
                        std::cerr << "Trino 484 rejected or did not receive the node announcement\n";
                    }
                } catch (const std::exception&) {
                    std::cerr << "Trino 484 node announcement failed\n";
                }
                lock.lock();
            } while (!wake.wait_for(lock, std::chrono::seconds(5), [&] { return stopping; }));
        });
    }
    std::cout << port << std::endl;
    const auto listened = server.listen_after_bind();
    if (announcer.joinable()) {
        {
            const std::lock_guard<std::mutex> lock(announce_mutex);
            stopping = true;
        }
        wake.notify_one();
        announcer.join();
    }
    return listened ? 0 : 1;
}

}
