#include "server/local_worker.hpp"
#include "server/trino_node.hpp"

#include "duckdb.h"
#include "httplib.hpp"
#include "engine/duckdb_memory.hpp"
#include "engine/query_memory.hpp"
#include "exchange/direct_exchange_client.hpp"
#include "exchange/upstream_task_failure.hpp"
#include "protocol/bigint_page.hpp"
#include "protocol/result_http.hpp"
#include "plan/unsupported_fragment.hpp"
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
#include <unordered_set>
#include <utility>
#include <vector>

namespace xduckdb::server {
namespace {

using namespace duckdb_httplib_openssl;
using task::ScanState;
constexpr std::size_t pending_task_limit = 128;
constexpr std::size_t reserved_http_threads = 4;
constexpr std::size_t reserved_update_waiters = 1;
constexpr auto task_readback_interval = std::chrono::milliseconds(200);
using Clock = std::chrono::steady_clock;
using WallClock = std::chrono::system_clock;
using Nanoseconds = std::chrono::nanoseconds;

// 每台 Worker 独立计数，等待名额随 HTTP 池一起扩展。
struct RequestWaitBudget {
    const std::size_t limit;
    std::atomic<std::size_t> used{0};
};

// Task 锁与长轮询共享等待额度，为无关 Task 和节点控制请求预留 HTTP 线程。
class RequestWaitSlot {
public:
    explicit RequestWaitSlot(RequestWaitBudget& waiting, std::atomic<std::size_t>* update_waiters = nullptr)
        : waiting_(waiting), update_waiters_(update_waiters) {}

    bool acquire()
    {
        if (acquired_ != nullptr) {
            return true;
        }
        return reserve(waiting_.used, waiting_.limit) ||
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

    RequestWaitBudget& waiting_;
    std::atomic<std::size_t>* update_waiters_;
    std::atomic<std::size_t>* acquired_ = nullptr;
};

// 先尝试无等待获取 Task 锁；锁被占用且当前线程属于可排队请求时，才消耗有限的长轮询等待名额。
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
    enum Reason {
        active_tasks,
        retained_tasks,
        unregistered_task,
        lock_wait,
        pending_tasks,
        stopping,
        split_queue_capacity,
        split_queue_batch_too_large,
        split_queue_tracked_limit,
    };

    TaskHttpRejections()
    {
        for (auto& count : counts_) std::atomic_init(&count, std::uint64_t{0});
        std::atomic_init(&abandoned_tasks_, std::uint64_t{0});
    }

    void record_abandoned_task()
    {
        abandoned_tasks_.fetch_add(1, std::memory_order_relaxed);
    }

    void record_queue_rejection()
    {
        queue_rejections_.fetch_add(1, std::memory_order_relaxed);
    }

    void reject(
        Response& response,
        Reason reason,
        task::SplitQueueCapacityKind capacity_kind = task::SplitQueueCapacityKind::pending_backpressure_retryable)
    {
        Reason metric_reason = reason;
        if (reason == split_queue_capacity &&
            capacity_kind != task::SplitQueueCapacityKind::pending_backpressure_retryable) {
            metric_reason = capacity_kind == task::SplitQueueCapacityKind::batch_exceeds_pending_limit_permanent
                                ? split_queue_batch_too_large
                                : split_queue_tracked_limit;
        }
        counts_[metric_reason].fetch_add(1, std::memory_order_relaxed);
        if (reason == split_queue_capacity &&
            capacity_kind != task::SplitQueueCapacityKind::pending_backpressure_retryable) {
            response.status = 413;
            response.set_header("X-XDuckDB-Unavailable-Reason",
                                capacity_names_[static_cast<std::size_t>(capacity_kind)]);
            response.set_content(R"({"error":"split queue admission rejected","retryable":false})",
                                 "application/json");
            return;
        }
        response.status = 503;
        response.set_header("X-XDuckDB-Unavailable-Reason", names_[reason]);
        if (reason == split_queue_capacity) {
            // pending 积压会随消费释放；Coordinator 可稍后用同一幂等 TaskUpdate 重试。
            response.set_header("Retry-After", "1");
            response.set_content(R"({"error":"split queue capacity exceeded","retryable":true})",
                                 "application/json");
        }
    }

    void send(Response& response, std::uint64_t prefetch_inflight_bytes,
              const engine::DuckDBMemoryBudget* allocation) const
    {
        std::ostringstream body;
        body << R"({"task_http_503":{)";
        constexpr std::size_t retryable_limit = static_cast<std::size_t>(split_queue_capacity) + 1;
        for (std::size_t index = 0; index < retryable_limit; ++index) {
            if (index != 0) body << ',';
            body << std::quoted(names_[index]) << ':' << counts_[index].load(std::memory_order_relaxed);
        }
        body << R"(},"task_http_413":{)";
        for (std::size_t index = retryable_limit; index < names_.size(); ++index) {
            if (index != retryable_limit) body << ',';
            body << std::quoted(names_[index]) << ':' << counts_[index].load(std::memory_order_relaxed);
        }
        body << R"(},"task_lifecycle":{"abandoned_tasks":)"
             << abandoned_tasks_.load(std::memory_order_relaxed)
             << R"(},"http_queue_rejections":)" << queue_rejections_.load(std::memory_order_relaxed)
             << R"(,"exchange_prefetch_inflight_bytes":)" << prefetch_inflight_bytes;
        if (allocation) {
            body << ",\"duckdb_allocation_limit_bytes\":" << allocation->limit()
                 << ",\"duckdb_allocation_reserved_bytes\":" << allocation->reserved();
        }
        body << '}';
        response.set_content(body.str(), "application/json");
    }

private:
    static constexpr std::array names_{
        "active_task_limit",
        "retained_task_limit",
        "task_not_registered",
        "task_lock_wait_limit",
        "pending_task_limit",
        "worker_shutting_down",
        "split_queue_capacity",
        "split_queue_batch_too_large",
        "split_queue_tracked_limit",
    };
    static constexpr std::array capacity_names_{
        "split_queue_capacity",
        "split_queue_batch_too_large",
        "split_queue_tracked_limit",
    };
    std::array<std::atomic<std::uint64_t>, names_.size()> counts_;
    std::atomic<std::uint64_t> abandoned_tasks_{0};
    std::atomic<std::uint64_t> queue_rejections_{0};
};

// 孤儿 Task 租约超时使用 Trino 484 的 ABANDONED_TASK 错误码，避免 Coordinator 把失联控制面
// 遗留的计算和页面资源误判成普通执行失败。
void fail_abandoned_task(task::ScanTask& scan, Clock::time_point last_control_heartbeat,
                         Clock::time_point now)
{
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(now - last_control_heartbeat).count();
    scan.fail_abandoned("Task has not been accessed by the Coordinator for " +
                       std::to_string(seconds) + " seconds; abandoned task");
}

// 映射为 Trino TaskStatus.state 字符串。多个本地执行状态对外合并为 RUNNING，
// FLUSHING 用于输出排空；未知状态说明状态机遗漏分支，必须 fail fast 而不是伪造 RUNNING。
const char* state_name(ScanState state)
{
    switch (state) {
        case ScanState::waiting_for_input:
        case ScanState::running:
        case ScanState::ready_for_remote:
        case ScanState::waiting_for_scan:
        case ScanState::waiting_for_source:
        case ScanState::blocked_on_output:
            return "RUNNING";
        case ScanState::draining:
            return "FLUSHING";
        case ScanState::finished:
            return "FINISHED";
        case ScanState::canceled:
            return "CANCELED";
        case ScanState::aborted:
            return "ABORTED";
        case ScanState::failed:
            return "FAILED";
    }
    throw std::logic_error("Unknown local task state");
}

// 解析 X-Trino-Max-Size 并转换为字节目标。该值只是单页响应的目标大小，最终还受协议硬上限约束；
// 缺省、非法数值或未知单位属于请求合同错误，由路由层转换为 400。
std::size_t response_limit(const Request& request)
{
    // X-Trino-Max-Size 是消费者声明的单次取页目标大小，不是硬上限。
    // 未提供时使用协议默认值；解析失败或单位非法按请求合同错误返回 400，最终数值截断到单页响应上限。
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

// 输出本地回放模式使用的精简状态 JSON。正式注册模式的完整 TaskInfo 由 TaskEntry 读回路径生成。
void respond_state(const task::ScanTask& scan, Response& response)
{
    // 回放状态接口。完整 TaskInfo/TaskStatus 需要通过原版 Java codec 对照。
    response.set_content(std::string("{\"state\":\"") + state_name(scan.state()) + "\"}", "application/json");
}

// 把纳秒持续时间格式化为 Trino Duration 的精简文本；零值仍返回 "0s"，避免把未知指标伪装成真实采样。
std::string duration_text(Nanoseconds duration)
{
    const auto nanos = duration.count();
    if (nanos == 0) {
        return "0s";
    }
    if (nanos % 1'000'000'000 == 0) {
        return std::to_string(nanos / 1'000'000'000) + "s";
    }
    if (nanos % 1'000'000 == 0) {
        return std::to_string(nanos / 1'000'000) + "ms";
    }
    if (nanos % 1'000 == 0) {
        return std::to_string(nanos / 1'000) + "us";
    }
    return std::to_string(nanos) + "ns";
}

// 把稳态时间点转换为带毫秒和 UTC 时区的 Trino 风格时间字符串，供诊断 JSON 和 TaskInfo 时间字段使用。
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

// 读取当前 HTTP/调度工作线程的 CPU 时间。clock_gettime 不可用时返回 nullopt，
// 诊断 JSON 因此省略或保留旧值，不能把一次失败采样写成零 CPU。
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
    std::size_t page_memory = 0;
    std::size_t peak_page_memory = 0;
    WallClock::time_point created = WallClock::now();
    Clock::time_point admitted = Clock::now();
    std::optional<Clock::time_point> first_start;
    std::optional<Clock::time_point> end;
    Nanoseconds scheduled{0};
    Nanoseconds cpu{0};
    Nanoseconds output_blocked{0};
    std::optional<Clock::time_point> output_blocked_since;

    // 用同一时间锚点生成 Task 的 UTC 时间，持续时间用单调时钟计算。
    std::string timestamp(Clock::time_point time) const
    {
        return instant(created + std::chrono::duration_cast<WallClock::duration>(time - admitted));
    }

    void resume_output(Clock::time_point now)
    {
        if (output_blocked_since) {
            output_blocked += std::chrono::duration_cast<Nanoseconds>(now - *output_blocked_since);
            output_blocked_since.reset();
        }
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
    std::string timing;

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
        if (!status_only) response.set_header("X-XDuckDB-Task-Timing", timing);
        response.set_content(status_only ? status : info, "application/json");
    }
};

class Connection {
public:
    Connection() = default;
    explicit Connection(duckdb_database database, std::uint64_t operator_memory_bytes = 0)
    {
        if (duckdb_connect(database, &handle) != DuckDBSuccess) {
            throw std::runtime_error("Could not open a DuckDB Task connection");
        }
        try {
            engine::apply_connection_operator_memory_limit(handle, operator_memory_bytes);
        } catch (...) {
            duckdb_disconnect(&handle);
            throw;
        }
    }
    ~Connection() { close(); }
    // duckdb_disconnect 对空句柄和重复关闭安全，因此终态提前关闭后析构再次调用不会二次释放。
    void close() { duckdb_disconnect(&handle); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    duckdb_connection handle = nullptr;
};

struct QueryPageMemory {
    explicit QueryPageMemory(std::uint64_t bytes) : limit(bytes) {}
    const std::uint64_t limit;
    // 每个 DuckDB Connection 分别设置的 operator_memory_limit。
    // 当前与 Query Page 份额使用同一 Session 数值，但它不是跨 Connection 的
    // 共享算子总额，也不替代进程级内存核算。
    const std::uint64_t operator_limit = limit;
    std::uint64_t reserved = 0;
    std::uint64_t receiving = 0;
};

struct NodePageMemory {
    explicit NodePageMemory(std::uint64_t bytes) : limit(bytes) {}
    const std::uint64_t limit;
    // 节点、查询及 Task 余额在同一把锁下记账。禁止持锁执行算子或清理。
    std::mutex mutex;
    std::uint64_t reserved = 0;
    std::uint64_t receiving = 0;
};

struct TaskEntry {
    TaskEntry(duckdb_database database, const std::string& catalog_id, const std::filesystem::path& warehouse,
              std::string_view request, std::string id, std::uint64_t buffer_version, std::int64_t instance,
              task::FetchRemote fetch, const std::string& s3_prefix, bool scan_aggregation, bool final_aggregation,
              bool join_pipeline, const TrinoNode* node, int port, std::size_t hash_output_buffer_bytes,
              NodePageMemory& node_memory, std::shared_ptr<QueryPageMemory> query_memory, bool exchange_prefetch,
              task::SplitQueueLimits split_queue_limits,
              std::unordered_set<std::uint32_t> initial_closed_buffers = {})
        : connection(database, query_memory ? query_memory->operator_limit : 0),
          scan(connection.handle, catalog_id, warehouse, request, protocol::result_buffer_bytes, id,
               std::move(fetch), s3_prefix, database, scan_aggregation, final_aggregation, join_pipeline,
               hash_output_buffer_bytes, exchange_prefetch,
               task::QueryMemoryLimit{query_memory ? query_memory->operator_limit : 0}, split_queue_limits,
               std::move(initial_closed_buffers)),
          wire{std::move(id), 1, buffer_version}, instance_id(std::to_string(instance)),
          node_id(node ? std::string_view(node->id()) : std::string_view{}),
          worker_uri(node ? node->uri(port) : std::string{}), query_memory(std::move(query_memory)),
          node_memory_(node_memory) {}

    TaskEntry(std::string id, std::int64_t instance, const TrinoNode& node, int port, NodePageMemory& node_memory,
              bool abort)
        : scan(abort ? ScanState::aborted : ScanState::canceled),
          wire{std::move(id), 1, 0}, instance_id(std::to_string(instance)), node_id(node.id()),
          worker_uri(node.uri(port)), node_memory_(node_memory)
    {
        wire.end = wire.admitted;
        finished_at.store(wire.end->time_since_epoch().count());
        publish_readback();
    }

    // 计划绑定失败发生在完整 ScanTask 构造之前。先登记终态 Task，让 Coordinator
    // 能通过正式 TaskStatus 读取稳定错误码，避免 POST 400 与状态轮询之间的竞争。
    TaskEntry(std::string id, std::int64_t instance, const TrinoNode& node, int port,
              NodePageMemory& node_memory, std::shared_ptr<QueryPageMemory> query_memory,
              std::string rejection_detail)
        : scan(ScanState::failed), wire{std::move(id), 1, 0}, instance_id(std::to_string(instance)),
          node_id(node.id()), worker_uri(node.uri(port)), query_memory(std::move(query_memory)),
          node_memory_(node_memory)
    {
        scan.fail_plan_rejection(std::move(rejection_detail));
        wire.end = wire.admitted;
        finished_at.store(wire.end->time_since_epoch().count());
        publish_readback();
    }

    ~TaskEntry()
    {
        if (receiving_) release_prefetch();
        if (query_memory && wire.page_memory != 0) reserve_page_memory(0);
    }

    bool reserve_prefetch()
    {
        const std::lock_guard<std::mutex> lock(node_memory_.mutex);
        constexpr auto bytes = protocol::max_result_response_bytes;
        // 给按需拉取和结果输出保留空间。空间不足时仍可按旧路径推进。
        constexpr auto headroom = 2 * bytes;
        if (!query_memory || receiving_ ||
            node_memory_.limit - node_memory_.reserved - node_memory_.receiving < headroom ||
            query_memory->limit - query_memory->reserved - query_memory->receiving < headroom) return false;
        query_memory->receiving += bytes;
        node_memory_.receiving += bytes;
        receiving_ = true;
        return true;
    }

    void finish_prefetch()
    {
        if (ended()) {
            release_prefetch();
            return;
        }
        changed(true);
    }

    void changed(bool received = false)
    {
        refresh_page_memory(received);
        const auto now = Clock::now();
        if (scan.state() == ScanState::blocked_on_output) {
            if (!wire.output_blocked_since) wire.output_blocked_since = now;
        } else {
            wire.resume_output(now);
        }
        if (terminal(scan.state()) && !ended()) {
            // 终态 readback 发布前先关闭 DuckDB 连接。Connection::close 可重复调用，
            // TaskEntry 析构时的再次关闭是 no-op，不会影响终态 JSON 中已经固化的信息。
            connection.close();
            wire.end = Clock::now();
            finished_at.store(wire.end->time_since_epoch().count());
        }
        advance_version();
    }

    void pages_changed()
    {
        if (refresh_page_memory()) advance_version();
    }

    // 调用方持有节点额度锁，读取时不获取 Task 锁。
    std::size_t page_memory() const { return wire.page_memory; }
    bool ended() const { return finished_at.load() != 0; }

    // POST TaskUpdate、GET Task/TaskStatus 和 DELETE Task 刷新控制面租约。
    void record_control_heartbeat()
    {
        last_control_heartbeat.store(Clock::now().time_since_epoch().count(),
                                    std::memory_order_release);
    }

    Clock::time_point control_heartbeat() const
    {
        return Clock::time_point(
            Clock::duration(last_control_heartbeat.load(std::memory_order_acquire)));
    }

    TaskReadback make_readback() const;
    void publish_readback();

    Connection connection;
    task::ScanTask scan;
    TaskWire wire;
    std::string instance_id;
    const std::string_view node_id;
    const std::string worker_uri;
    const std::shared_ptr<QueryPageMemory> query_memory;
    Clock::time_point last_readback{};
    // 只记录 Coordinator 控制面访问。结果页和 ACK 来自 Worker 间 Exchange 数据面，不能续租。
    std::atomic<Clock::duration::rep> last_control_heartbeat{
        Clock::now().time_since_epoch().count()};
    std::shared_ptr<const TaskReadback> readback;
    // 算子长时间持有 Task 锁时，状态轮询只等快照发布，不参与 Task 锁竞争。
    std::mutex readback_mutex;
    std::condition_variable readback_updated;
    std::mutex mutex;
    std::condition_variable updated;
    std::atomic<Clock::duration::rep> finished_at{0};
    bool scheduled = false;
    bool prefetch_scheduled = false;

private:
    enum class PageQuota { available, query, node };

    void release_prefetch_locked()
    {
        query_memory->receiving -= protocol::max_result_response_bytes;
        node_memory_.receiving -= protocol::max_result_response_bytes;
        receiving_ = false;
    }

    void release_prefetch()
    {
        const std::lock_guard<std::mutex> lock(node_memory_.mutex);
        release_prefetch_locked();
    }

    PageQuota reserve_page_memory(std::size_t bytes, bool received = false)
    {
        const std::lock_guard<std::mutex> lock(node_memory_.mutex);
        if (query_memory) {
            if (received) release_prefetch_locked();
            const auto in_query = query_memory->reserved - wire.page_memory;
            const auto on_node = node_memory_.reserved - wire.page_memory;
            if (bytes > query_memory->limit - in_query - query_memory->receiving) return PageQuota::query;
            if (bytes > node_memory_.limit - on_node - node_memory_.receiving) return PageQuota::node;
            query_memory->reserved = in_query + bytes;
            node_memory_.reserved = on_node + bytes;
        }
        wire.page_memory = bytes;
        wire.peak_page_memory = std::max(wire.peak_page_memory, bytes);
        return PageQuota::available;
    }

    bool refresh_page_memory(bool received = false)
    {
        const auto bytes = scan.retained_page_bytes();
        if (bytes == wire.page_memory && !received) return false;
        const auto quota = reserve_page_memory(bytes, received);
        if (quota != PageQuota::available) {
            // 算子和取页均在释放 Task 锁前结算，超限的页不会发布到 HTTP 响应。
            scan.fail_resource(quota == PageQuota::query
                ? "Query exceeded its per-node memory limit of " + std::to_string(query_memory->limit) +
                    " bytes for retained Exchange pages"
                : "Worker exceeded its Exchange memory limit of " + std::to_string(node_memory_.limit) + " bytes");
            reserve_page_memory(0);
        }
        return true;
    }

    void advance_version()
    {
        ++wire.version;
        updated.notify_all();
    }

    NodePageMemory& node_memory_;
    bool receiving_ = false;
};

class TaskScheduler {
public:
    // 构造计算、Direct Exchange 和可选预取三组作业池；线程数是进程内固定资源预算。
    TaskScheduler(bool enable_prefetch, std::size_t compute_threads) : compute_(compute_threads)
    {
        if (enable_prefetch) prefetch_.emplace(2);
    }

    // 按计算、远端取页、预取顺序停止。Executor::stop() 会 join 已出队回调，
    // 因此返回后不能再有调度器回调访问 Task 或其 DuckDB 连接。
    void stop()
    {
        // 首先拒绝新的计算作业，再回收所有可能唤醒计算的 I/O 作业。
        compute_.stop();
        exchange_.stop();
        if (prefetch_) prefetch_->stop();
    }

    // 调用方必须持有 Task 锁；同一 Task 最多登记一个执行作业。调度锁只在 Executor 内部保护队列，
    // 实际 step/fetch 在回调取得 Task 锁后执行，避免慢操作阻塞注册表和其他 Task。
    void schedule(const std::shared_ptr<TaskEntry>& task, std::chrono::milliseconds delay = std::chrono::milliseconds(0))
    {
        const auto state = task->scan.state();
        if (task->scheduled || terminal(state) || state == ScanState::draining) {
            return;
        }
        const bool fetch = state == ScanState::ready_for_remote;
        if (fetch) delay = std::max(delay, task->scan.remote_retry_delay());
        auto wake = (fetch ? exchange_ : compute_).submit([this, task, fetch] {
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
                task->wire.resume_output(started);
                if (!task->wire.first_start) {
                    task->wire.first_start = started;
                }
                if (!task->node_id.empty() && started - task->last_readback >= task_readback_interval &&
                    std::atomic_load(&task->readback)->version != task->wire.version) {
                    task->publish_readback();
                }
                const auto cpu_start = thread_cpu_time();
                try {
                    // 连续的小批次复用当前计算线程。每一步都检查页额度变化，交接、等待和终态立即让出。
                    // 到达时间片后不再启动下一步，避免长扫描一直占用 Task 锁或饿死其他查询。
                    const auto deadline = started + std::chrono::microseconds(500);
                    for (unsigned step = 0; step < 16; ++step) {
                        if (task->scan.step() != ScanState::running || Clock::now() >= deadline ||
                            task->scan.retained_page_bytes() != task->wire.page_memory) break;
                    }
                } catch (const exchange::UpstreamTaskFailure& error) {
                    task->scan.fail_upstream_task(error.what());
                    std::cerr << "Upstream Task failed: " << error.what() << '\n';
                } catch (const task::ResourceLimitExceeded& error) {
                    // ScanTask::step() 已写入资源类型和诊断，状态接口优先返回资源错误码。
                    std::cerr << "Resource limit exceeded: " << error.what() << '\n';
                } catch (const std::overflow_error& error) {
                    // ScanTask 已设置数值溢出终态，避免通用消息覆盖专用错误分类。
                    std::cerr << "Numeric overflow: " << error.what() << '\n';
                } catch (const std::domain_error& error) {
                    // ScanTask 已设置除零终态，保留 Trino 专用错误码。
                    std::cerr << "Division by zero: " << error.what() << '\n';
                } catch (const std::exception& error) {
                    // ScanTask 已释放资源并切换为 FAILED；保留可分类的诊断原因，
                    // 避免 Coordinator 只能看到无 code 的固定扫描失败。
                    const auto detail = std::string("Native execution failed: ") + error.what();
                    task->scan.fail_generic(detail);
                    std::cerr << "Native Task execution failed: " << detail << '\n';
                } catch (...) {
                    constexpr auto detail = "Native execution failed with an unknown exception";
                    task->scan.fail_generic(detail);
                    std::cerr << detail << '\n';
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
            } else if (next == ScanState::waiting_for_scan || next == ScanState::waiting_for_source) {
                // DuckDB 可能直接产出结果或结束，不再请求输入。保留定时回调兜底。
                schedule(task, std::chrono::milliseconds(2));
            }
        }, delay);
        task->scheduled = true;
        if (state == ScanState::waiting_for_source && wake) task->scan.wake_on_input(wake);
        if (fetch && prefetch_ && !task->prefetch_scheduled && task->scan.can_prefetch()) {
            task->prefetch_scheduled = true;
            prefetch_->submit([this, task] {
                std::unique_lock<std::mutex> lock(task->mutex);
                const auto state = task->scan.state();
                if (!terminal(state) && state != ScanState::draining && task->scan.can_prefetch() &&
                    task->reserve_prefetch()) {
                    task->scan.prefetch_remote_page(lock);
                    const bool ended = task->ended();
                    task->finish_prefetch();
                    if (!ended && task->ended()) task->publish_readback();
                }
                task->prefetch_scheduled = false;
                if (task->scan.state() == ScanState::waiting_for_input) schedule(task);
            }, std::chrono::milliseconds(0));
        }
    }

private:
    task::Executor compute_;
    task::Executor exchange_{4};
    std::optional<task::Executor> prefetch_;
};

// 序列化 Trino TaskStatus。错误分支按数值、除零、交换超时、资源、计划拒绝、上游失败和通用失败
// 的优先级选择首个权威原因；所有消息只含分类诊断，不输出凭据、完整 QueryInfo 或存储地址。
std::string task_status(const task::ScanTask& scan, const TaskWire& wire, std::string_view node,
                        std::string_view worker_uri, std::string_view instance)
{
    std::ostringstream json;
    const auto scheduler = scan.split_scheduler_snapshot();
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
             << R"(,"suppressed":[],"stack":[],"errorCode":)";
        if (scan.resource_failure_kind() == task::ResourceLimitExceeded::Kind::duckdb_spill ||
            scan.resource_failure_kind() == task::ResourceLimitExceeded::Kind::upstream_spill) {
            json << R"({"code":131078,"name":"EXCEEDED_SPILL_LIMIT","type":"INSUFFICIENT_RESOURCES"}}])";
        } else {
            json << R"({"code":131079,"name":"EXCEEDED_LOCAL_MEMORY_LIMIT","type":"INSUFFICIENT_RESOURCES"}}])";
        }
    } else if (!scan.plan_rejection().empty()) {
        // Trino 依赖 TaskFailure.errorCode 对远端 Task 失败分类；缺失错误码时
        // 顶层可能回退成 GENERIC_INTERNAL_ERROR。这里固定返回 REMOTE_TASK_ERROR。
        json << R"([{"type":"XDuckDBUnsupportedFragment","message":)"
             << std::quoted(scan.plan_rejection())
             << R"(,"suppressed":[],"stack":[],"errorCode":{"code":65542,"name":"REMOTE_TASK_ERROR","type":"INTERNAL_ERROR"}}])";
    } else if (!scan.upstream_failure().empty()) {
        json << R"([{"type":"XDuckDBUpstreamTaskFailure","message":)"
             << std::quoted(scan.upstream_failure())
             << R"(,"suppressed":[],"stack":[],"errorCode":{"code":65542,"name":"REMOTE_TASK_ERROR","type":"INTERNAL_ERROR"}}])";
    } else if (scan.abandoned()) {
        json << R"([{"type":"XDuckDBAbandonedTask","message":)"
             << std::quoted(scan.failure_message())
             << R"(,"suppressed":[],"stack":[],"errorCode":{"code":65553,"name":"ABANDONED_TASK","type":"INTERNAL_ERROR"}}])";
    } else if (!scan.failure_message().empty()) {
        json << R"([{"type":"XDuckDBScanFailure","message":)"
             << std::quoted(scan.failure_message())
             << R"(,"suppressed":[],"stack":[],"errorCode":{"code":65536,"name":"GENERIC_INTERNAL_ERROR","type":"INTERNAL_ERROR"}}])";
    } else if (scan.state() == ScanState::failed) {
        json << R"([{"type":"XDuckDBScanFailure","message":"Native Iceberg scan failed","suppressed":[],"stack":[]}])";
    } else {
        json << "[]";
    }
    // 和缓冲区满一样，通知 Coordinator 推进下游 Task 的调度与封口。
    const bool output_blocked = scan.state() == ScanState::blocked_on_output ||
                                (scan.state() == ScanState::draining && scan.can_add_buffers());
    json << R"(,"queuedPartitionedDrivers":)" << scheduler.queued_drivers
         << R"(,"runningPartitionedDrivers":)" << scheduler.running_drivers
         << R"(,"outputBufferStatus":{"outputBuffersVersion":)"
         << wire.buffer_version << R"(,"overutilized":)"
         << (output_blocked ? "true" : "false")
         << R"(,"exchangeSinkInstanceHandleUpdateRequired":false},"outputDataSize":")" << scan.output_bytes()
         << R"(B","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","memoryReservation":")" << wire.page_memory
         << R"(B","peakMemoryReservation":")" << wire.peak_page_memory
         << R"(B","revocableMemoryReservation":"0B","fullGcCount":0,"fullGcTime":"0s",)"
         << R"("dynamicFiltersVersion":0,"queuedPartitionedSplitsWeight":)" << scheduler.queued_weight
         << R"(,"runningPartitionedSplitsWeight":)" << scheduler.running_weight << '}';
    return json.str();
}

// 在已生成 TaskStatus 外补充 Trino TaskInfo 的心跳、输出缓冲、统计和无更多 split 列表。
// 本函数只读取 ScanTask 的锁内快照和 TaskWire 原子/统计字段，不触发执行或网络访问。
std::string task_info(const task::ScanTask& scan, const TaskWire& wire, std::string_view status)
{
    const auto heartbeat = instant(WallClock::now());
    const auto state = scan.state();
    const bool done = terminal(state);
    const bool can_add_buffers = scan.can_add_buffers();
    const char* buffer_state = can_add_buffers ? "OPEN" : "NO_MORE_BUFFERS";
    if (state == ScanState::draining) {
        buffer_state = can_add_buffers ? "NO_MORE_PAGES" : "FLUSHING";
    } else if (state == ScanState::finished || state == ScanState::canceled) {
        buffer_state = "FINISHED";
    } else if (state == ScanState::failed) {
        buffer_state = "FAILED";
    } else if (state == ScanState::aborted) {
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
    const auto output_blocked = wire.output_blocked +
        (wire.output_blocked_since ? std::chrono::duration_cast<Nanoseconds>(stats_time - *wire.output_blocked_since)
                                   : Nanoseconds::zero());
    json << "],\"stats\":{\"createTime\":\"" << instant(wire.created) << '"';
    if (wire.first_start) {
        json << ",\"firstStartTime\":\"" << wire.timestamp(*wire.first_start) << '"';
    }
    if (wire.end) {
        json << ",\"endTime\":\"" << wire.timestamp(*wire.end) << '"';
    }
    json << ",\"elapsedTime\":\"" << elapsed.count() << "ns\",\"queuedTime\":\"" << queued.count()
         << "ns\",\"totalScheduledTime\":\"" << wire.scheduled.count() << "ns\",\"totalCpuTime\":\"" << wire.cpu.count()
         << R"(ns","userMemoryReservation":")" << wire.page_memory
         << R"(B","peakUserMemoryReservation":")" << wire.peak_page_memory
         << R"(B","revocableMemoryReservation":"0B","spilledDataSize":"0B",)"
         << R"("totalBlockedTime":")" << duration_text(output_blocked)
         << R"(","blockedReasons":[],"physicalInputDataSize":")"
         << scan.physical_input_metrics().compressed_bytes
         << R"(B","physicalInputReadTime":")"
         << duration_text(std::chrono::nanoseconds(scan.physical_input_metrics().read_ns)) << R"(",)"
         << R"("internalNetworkInputDataSize":")" << scan.remote_bytes()
         << R"(B","processedInputDataSize":")" << scan.processed_input_metrics().processed_bytes
         << R"(B","inputBlockedTime":"0s","processedInputPositions":)"
         << scan.processed_input_metrics().processed_rows
         << R"(,"physicalInputPositions":)"
         << scan.physical_input_metrics().selected_rows
         << R"(,"outputDataSize":")"
         << scan.output_bytes() << "B\",\"outputPositions\":" << scan.output_rows()
         << R"(,"outputBlockedTime":")" << duration_text(output_blocked)
         << R"(","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","fullGcTime":"0s",)"
         << R"("pipelines":[]},"needsPlan":false})";
    return json.str();
}

// 输出 Task 级脱敏计时。累计时间允许与墙钟并行，不能相加；进行中的阶段用当前时间补算区间。
std::string task_timing(const task::ScanTiming& timing, const TaskWire& wire)
{
    const auto until = wire.end.value_or(Clock::now());
    const auto interval = [&](std::optional<Clock::time_point> start) {
        return start ? std::chrono::duration_cast<Nanoseconds>(until - *start) : Nanoseconds::zero();
    };
    const auto stamp = [&](std::optional<Clock::time_point> time) {
        return time ? std::to_string(std::chrono::duration_cast<Nanoseconds>(*time - wire.admitted).count()) : "null";
    };
    std::ostringstream json;
    json << "{\"scan_ns\":" << timing.parquet.count()
         << ",\"partition_encode_ns\":" << timing.partition_encode.count()
         << ",\"output_blocked_ns\":" << (wire.output_blocked + interval(wire.output_blocked_since)).count()
         << ",\"fetch_ns\":" << (timing.fetch + interval(timing.fetch_started) + interval(timing.prefetch_started)).count()
         << ",\"fetch_attempts\":" << timing.fetch_attempts
         << ",\"fetch_empty\":" << timing.fetch_empty << ",\"fetch_retries\":" << timing.fetch_retries
         << ",\"input_first_ns\":" << stamp(timing.first_input) << ",\"input_last_ns\":" << stamp(timing.last_input) << '}';
    return json.str();
}

// 输出有界 Exchange 诊断，包括分区首输出、ACK 区间和每个 RemoteSplit 的时间线。
// 来源数量超过上限时只保留计数和 inputs_truncated，避免状态接口随 Query 规模无限增长。
std::string exchange_timing(const task::ScanTiming& timing, const TaskWire& wire, std::string_view node)
{
    const auto stamp = [&](const task::TaskTime& time) {
        return time ? std::to_string(std::chrono::duration_cast<Nanoseconds>(*time - wire.admitted).count()) : "null";
    };
    std::ostringstream json;
    json << "{\"task_id\":" << std::quoted(wire.id) << ",\"node_id\":" << std::quoted(node)
         << ",\"first_output_ns\":" << stamp(timing.first_output) << ",\"partition_first_output_ns\":[";
    const char* separator = "";
    for (const auto& first_output : timing.partition_first_output) {
        json << separator << stamp(first_output);
        separator = ",";
    }
    json << "],\"partition_acknowledgements\":[";
    separator = "";
    for (const auto& ack : timing.partition_acknowledgements) {
        json << separator << "{\"bytes\":" << ack.bytes
             << ",\"first_ns\":" << stamp(ack.first) << ",\"last_ns\":" << stamp(ack.last) << '}';
        separator = ",";
    }
    json << "],\"inputs_truncated\":" << (timing.inputs_truncated ? "true" : "false") << ",\"inputs\":[";
    separator = "";
    for (const auto& input : timing.inputs) {
        json << separator << "{\"producer\":" << std::quoted(input.producer) << ",\"buffer\":" << input.buffer
             << ",\"available_ns\":" << stamp(input.available) << ",\"first_request_ns\":" << stamp(input.first_request)
             << ",\"first_response_ns\":" << stamp(input.first_response) << ",\"first_input_ns\":" << stamp(input.first_input)
             << ",\"last_input_ns\":" << stamp(input.last_input) << ",\"eos_ns\":" << stamp(input.eos)
             << ",\"accepted_bytes\":" << input.accepted_bytes << ",\"accepted_pages\":" << input.accepted_pages << '}';
        separator = ",";
    }
    const auto& work = timing.remote_page_work;
    json << "],\"duckdb_work\":{\"remote_pages_decoded\":" << work.pages << ",\"input_rows\":" << work.rows
         << ",\"peak_waiters\":" << work.peak_waiters
         << ",\"peak_readers\":" << work.peak_readers
         << ",\"probe_splits\":" << timing.probe_splits
         << ",\"filtered_probe_splits\":" << timing.filtered_probe_splits
         << ",\"first_probe_ns\":" << stamp(timing.first_probe)
         << ",\"paired_scans\":" << timing.paired_scans
         << ",\"page_framing_ns\":" << work.framing.count() << ",\"page_decode_ns\":" << work.decode.count()
         << ",\"input_chunk_ns\":" << work.chunk.count() << ",\"join_step_ns\":" << timing.join_step.count() << "}}";
    return json.str();
}

// 在 Task 状态锁保护下复制 TaskStatus、TaskInfo、执行统计和交换计时，形成可无锁发布的不可变读回快照。
TaskReadback TaskEntry::make_readback() const
{
    auto status = task_status(scan, wire, node_id, worker_uri, instance_id);
    auto info = task_info(scan, wire, status);
    return {std::move(status), std::move(info), wire.version, scan.scan_aggregation_splits(),
            scan.final_aggregation_finished(), scan.pipeline_joins(), scan.pipeline_aggregations(),
            scan.join_aggregation_finished(), scan.join_input_aggregation_finished(), task_timing(scan.timing(), wire)};
}

// 用新快照原子替换 shared_ptr，并更新最近发布时间；HTTP 读取线程无需长时间持有 Task 状态锁。
void TaskEntry::publish_readback()
{
    auto snapshot = std::make_shared<const TaskReadback>(make_readback());
    {
        std::lock_guard<std::mutex> lock(readback_mutex);
        std::atomic_store(&readback, std::move(snapshot));
    }
    readback_updated.notify_all();
    last_readback = Clock::now();
}

// 校验 Trino taskId 的 queryId 和三个数字片段；该 ID 同时用于日志、状态和内存按 Query 聚合。
void validate_task_id(std::string_view id)
{
    auto end = id.find('.');
    if (id.size() > 150 || end == 0 || end == std::string_view::npos ||
        id.substr(0, end).find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz_") != std::string_view::npos) {
        throw std::invalid_argument("Invalid Trino task ID");
    }
    for (int part = 0; part < 3; ++part) {
        const auto start = end + 1;
        end = id.find('.', start);
        const auto number = id.substr(start, end - start);
        std::uint32_t value = 0;
        const auto result = std::from_chars(number.data(), number.data() + number.size(), value);
        if ((end == std::string_view::npos) != (part == 2) || result.ec != std::errc{} ||
            result.ptr != number.data() + number.size() || value > INT32_MAX) {
            throw std::invalid_argument("Invalid Trino task ID");
        }
    }
}

// 生成兼容 Trino /v1/memory 的精简 JSON。先在锁内复制有界 reservation，再在锁外拼字符串，避免 HTTP 序列化持锁。
std::string memory_info(NodePageMemory& node_memory,
                        const std::unordered_map<std::string, std::shared_ptr<TaskEntry>>& tasks)
{
    std::vector<std::pair<std::string_view, std::size_t>> reservations;
    reservations.reserve(tasks.size());
    std::uint64_t reserved;
    {
        const std::lock_guard<std::mutex> lock(node_memory.mutex);
        for (const auto& [id, task] : tasks) {
            const auto bytes = task->page_memory();
            if (bytes != 0) reservations.emplace_back(id, bytes);
        }
        reserved = node_memory.reserved;
    }
    std::unordered_map<std::string_view, std::uint64_t> queries;
    std::ostringstream by_task, by_query;
    const char* separator = "";
    for (const auto& [id, bytes] : reservations) {
        queries[id.substr(0, id.find('.'))] += bytes;
        by_task << separator << std::quoted(id) << ':' << bytes;
        separator = ",";
    }
    separator = "";
    for (const auto& [query, bytes] : queries) {
        by_query << separator << std::quoted(query) << ':' << bytes;
        separator = ",";
    }
    std::ostringstream body;
    body << R"({"availableProcessors":1,"systemCpuLoad":0,"pool":{"maxBytes":)" << node_memory.limit
         << R"(,"reservedBytes":)" << reserved << R"(,"reservedRevocableBytes":0,"queryMemoryReservations":{)"
         << by_query.str() << R"(},"queryMemoryAllocations":{},"taskMemoryReservations":{)" << by_task.str()
         << R"(},"taskMemoryRevocableReservations":{}}})";
    return body.str();
}

// 写入 Direct Exchange 客户端依赖的分页、实例和缓冲终态响应头。
void set_result_headers(Response& response, const std::string& instance, std::uint64_t token,
                        std::uint64_t next_token, bool complete, bool failed)
{
    response.set_header("X-Trino-Task-Instance-Id", instance);
    response.set_header("X-Trino-Page-Sequence-Id", std::to_string(token));
    response.set_header("X-Trino-Page-End-Sequence-Id", std::to_string(next_token));
    response.set_header("X-Trino-Buffer-Complete", complete ? "true" : "false");
    response.set_header("X-Trino-Task-Failed", failed ? "true" : "false");
}

// 解析 Coordinator 长轮询携带的当前 Task version；缺失表示不做版本条件判断，非法值直接返回 400。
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
                std::uint64_t exchange_memory_bytes, std::uint64_t query_memory_bytes,
                std::size_t active_task_limit, std::size_t exchange_request_bytes,
                std::size_t hash_output_buffer_bytes, const ShutdownConfig& shutdown,
                std::chrono::seconds control_lease_timeout,
                const engine::DuckDBMemoryBudget* allocation,
                bool scan_aggregation, bool final_aggregation, bool join_pipeline, bool exchange_prefetch,
                task::SplitQueueLimits split_queue_limits, std::size_t compute_threads)
{
    if (node || scan_aggregation || final_aggregation || join_pipeline) {
        Connection connection(database);
        if (scan_aggregation) task::register_scan_aggregation_functions(connection.handle);
        if (node || final_aggregation || join_pipeline) engine::RemotePageStream::register_function(connection.handle);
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
    // TaskStatus 和 TaskInfo 可同时到达。队列满时 httplib 会在解析路由前断开连接，包括 /v1/info。
    // 按准入上限给两类轮询留出排队空间，默认仍为 32，限制排队套接字总量。
    const auto queue_limit = std::clamp<std::size_t>(active_task_limit * 2, 32, 256);
    // 等待名额耗尽时空响应会触发新一轮请求。高并发下增加等待者，同时保留更新和控制请求的处理能力。
    const auto http_threads = std::clamp<std::size_t>(active_task_limit / 2, 8, 32);
    server.new_task_queue = [queue_limit, http_threads] { return new ThreadPool(http_threads, http_threads, queue_limit); };
    TaskHttpRejections rejections;
    server.set_error_logger([&rejections](const Error& error, const Request*) {
        if (error == Error::ResourceExhaustion) rejections.record_queue_rejection();
    });
    RequestWaitBudget blocking_requests{http_threads - reserved_http_threads};
    NodePageMemory node_memory(exchange_memory_bytes);
    std::unordered_map<std::string, std::shared_ptr<TaskEntry>> tasks;
    struct PendingTask {
        std::int64_t instance;
        Clock::time_point expires;
        std::unordered_set<std::uint32_t> closed_buffers;
    };
    std::unordered_map<std::string, PendingTask> pending_tasks;
    std::mutex registry_mutex;
    std::condition_variable registered;
    std::atomic<bool> shutting_down{false};
    // 注册线程发布单调时钟截止点。即使下一次注册阻塞，探针也不会永久返回就绪。
    std::atomic<Clock::time_point> registration_deadline{Clock::time_point::min()};
    std::mt19937_64 random(std::random_device{}());
    const auto new_instance = [&] { return std::uniform_int_distribution<std::int64_t>(1)(random); };
    TaskScheduler scheduler(exchange_prefetch, compute_threads);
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
    // 必须持有登记锁。终态与正在执行的 Task 共用保留上限和过期规则。
    const auto prune_finished_tasks = [&] {
        const auto deadline = (Clock::now() - std::chrono::minutes(5)).time_since_epoch().count();
        for (auto entry = tasks.begin(); entry != tasks.end();) {
            const auto end = entry->second->finished_at.load();
            if (end != 0 && end < deadline) {
                entry = tasks.erase(entry);
            } else {
                ++entry;
            }
        }
    };
    // 扫描非终态 Task 的 Coordinator 控制面租约。必须在 registry_mutex 内取快照并把失败收敛
    // 到 Task 自身锁外执行，避免与 POST/GET/DELETE 竞争；终态记录仍由 prune_finished_tasks 保留 5 分钟。
    const auto expire_abandoned_tasks = [&] {
        if (!node || control_lease_timeout == std::chrono::seconds::zero()) return;
        std::vector<std::shared_ptr<TaskEntry>> expired;
        const auto now = Clock::now();
        {
            const std::lock_guard<std::mutex> registry_lock(registry_mutex);
            for (const auto& [id, task] : tasks) {
                if (!task->ended() && now - task->control_heartbeat() >= control_lease_timeout) {
                    expired.push_back(task);
                }
            }
        }
        for (const auto& task : expired) {
            const std::lock_guard<std::mutex> task_lock(task->mutex);
            const auto heartbeat = task->control_heartbeat();
            if (!task->ended() && Clock::now() - heartbeat >= control_lease_timeout) {
                fail_abandoned_task(task->scan, heartbeat, Clock::now());
                task->changed();
                rejections.record_abandoned_task();
            }
        }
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
        server.Get("/readyz", [&](const Request&, Response& response) {
            const auto deadline = registration_deadline.load();
            response.status = !shutting_down.load() && Clock::now() < deadline ? 200 : 503;
            response.set_header("Cache-Control", "no-store");
        });
        server.Get("/v1/memory", [&](const Request&, Response& response) {
            const std::lock_guard<std::mutex> lock(registry_mutex);
            response.set_content(memory_info(node_memory, tasks), "application/json");
        });
        server.Get("/v1/xduckdb/metrics", [&](const Request&, Response& response) {
            std::uint64_t receiving;
            {
                const std::lock_guard<std::mutex> lock(node_memory.mutex);
                receiving = node_memory.receiving;
            }
            rejections.send(response, receiving, allocation);
        });
        server.set_logger([](const Request& request, const Response& response) {
            if (request.path.rfind("/v1/task/", 0) == 0 && response.status == 400) {
                std::cerr << "Trino rejected Task request: " + response.body + "\n";
            }
        });
        server.set_pre_routing_handler([&](const Request& request, Response& response) {
            if (request.path == "/v1/info" ||
                (request.method == "GET" && request.path == "/readyz") ||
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
    // POST 是 TaskUpdate 的唯一写入入口。首包在登记锁内完成 Task ID/容量检查、
    // 实例选择和 TaskEntry 构造；构造函数解码并绑定 Fragment，同时应用首批 split。
    // 已登记 Task 则在 Task 锁内调用 ScanTask::update()，复用首包计划并原子应用增量。
    // 这里只负责登记和版本推进，真正的调度在锁外由 TaskScheduler 执行。
    server.Post(route, [&](const Request& request, Response& response) {
        const auto id = task_id(request);
        if (node) validate_task_id(id);
        const auto query_id = std::string_view(id).substr(0, id.find('.'));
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
                const auto buffer_version = protocol::decode_output_buffers(request.body).version;
                prune_finished_tasks();
                std::size_t active = 0;
                std::shared_ptr<QueryPageMemory> query_memory;
                for (const auto& [existing_id, entry] : tasks) {
                    active += !entry->ended();
                    if (!query_memory && node &&
                        std::string_view(existing_id).substr(0, existing_id.find('.')) == query_id) {
                        query_memory = entry->query_memory;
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
                const auto closed_buffers = pending == pending_tasks.end()
                    ? std::unordered_set<std::uint32_t>{}
                    : pending->second.closed_buffers;
                if (node && !query_memory) {
                    query_memory = std::make_shared<QueryPageMemory>(
                        protocol::decode_query_memory_limit(request.body, query_memory_bytes, exchange_memory_bytes));
                }
                try {
                    // 构造 TaskEntry 会依次完成 TaskUpdate 解码、Fragment 绑定、输出缓冲
                    // 校验和首批 split 入队。这里不在登记锁内调度，避免网络或执行回调阻塞注册表。
                    task = std::make_shared<TaskEntry>(database, catalog_id, warehouse, request.body, id, buffer_version,
                                                      instance, fetch, s3_prefix, scan_aggregation, final_aggregation,
                                                      join_pipeline, node, port, hash_output_buffer_bytes, node_memory,
                                                      query_memory, exchange_prefetch, split_queue_limits,
                                                      closed_buffers);
                } catch (const plan::UnsupportedFragment& error) {
                    // 能力不支持不是请求格式错误。Trino 节点模式必须登记终态，
                    // 让 HttpRemoteTask 的状态轮询和重试读到同一个错误分类。
                    if (!node) {
                        throw;
                    }
                    task = std::make_shared<TaskEntry>(id, instance, *node, port, node_memory,
                                                      std::move(query_memory), error.what());
                    std::cerr << "Trino rejected Task request: " + std::string(error.what()) + "\n";
                } catch (const task::SplitQueueCapacityExceeded& error) {
                    // 首批容量不足时不构造和登记 Task；Coordinator 可稍后用同一首包重试。
                    rejections.reject(response, TaskHttpRejections::split_queue_capacity, error.kind());
                    return;
                }
                if (node) {
                    task->publish_readback();
                }
                if (pending != pending_tasks.end()) {
                    pending_tasks.erase(pending);
                }
                tasks.emplace(id, task);
                registered.notify_all();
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
        task->record_control_heartbeat();
        if (!created && !task->ended()) {
            const auto buffer_version = protocol::decode_output_buffers(request.body).version;
            // 已有 Task 复用首包计划；update() 内部重新解码完整请求并原子应用 split/缓冲变化。
            try {
                task->scan.update(request.body);
            } catch (const task::SplitQueueCapacityExceeded& error) {
                rejections.reject(response, TaskHttpRejections::split_queue_capacity, error.kind());
                return;
            }
            task->wire.buffer_version = std::max(task->wire.buffer_version, buffer_version);
            task->changed();
        }
        scheduler.schedule(task);
        respond(*task, response, false);
    });
    const auto get_task = [&](const Request& request, Response& response, bool status_only) {
        RequestWaitSlot wait{blocking_requests};
        auto task = lookup(request);
        if (!task && node && wait.acquire()) {
            // Coordinator 并发发出 POST 与状态请求。短等首包登记，避免正常乱序触发 503 和重试退避。
            const auto id = task_id(request);
            std::unique_lock<std::mutex> registry_lock(registry_mutex);
            registered.wait_for(registry_lock, std::chrono::milliseconds(25), [&] {
                const auto found = tasks.find(id);
                if (found == tasks.end()) return false;
                task = found->second;
                return true;
            });
        }
        if (!task) {
            if (node) rejections.reject(response, TaskHttpRejections::unregistered_task);
            else response.status = 404;
            return;
        }
        auto lock = node ? std::unique_lock<std::mutex>(task->mutex, std::try_to_lock)
                         : lock_task(task->mutex, wait);
        if (!lock) {
            if (node) {
                // 算子持锁期间继续返回已发布的状态。已有版本的轮询仍受共享等待额度约束。
                task->record_control_heartbeat();
                auto readback = std::atomic_load(&task->readback);
                const auto version = current_version(request);
                if (version && *version >= readback->version && wait.acquire()) {
                    std::unique_lock<std::mutex> snapshot_lock(task->readback_mutex);
                    task->readback_updated.wait_for(snapshot_lock, task_readback_interval, [&] {
                        readback = std::atomic_load(&task->readback);
                        return readback->version > *version;
                    });
                }
                readback->send(response, status_only);
            } else {
                rejections.reject(response, TaskHttpRejections::lock_wait);
            }
            return;
        }
        task->record_control_heartbeat();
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
    if (node) {
        server.Get(route + "/exchange-timing", [&](const Request& request, Response& response) {
            const auto task = lookup(request);
            if (!task) {
                response.status = 404;
                return;
            }
            if (!task->ended()) {
                response.status = 409;
                return;
            }
            const std::lock_guard<std::mutex> lock(task->mutex);
            response.set_content(exchange_timing(task->scan.timing(), task->wire, task->node_id), "application/json");
        });
    }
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
            // 广播超限后已禁止新增消费者。晚到的首个 GET 仍须按实例读取失败状态，
            // 否则 404 会覆盖原始资源错误。这里不登记消费者，也不推进 token。
            if (node && token == 0 && task->scan.state() == ScanState::failed &&
                !task->scan.resource_failure().empty() && std::string_view(task->scan.output_buffer_type()) == "BROADCAST") {
                set_result_headers(response, task->instance_id, token, token, true, true);
                response.status = 204;
                return;
            }
            response.status = 404;
            return;
        }
        auto result = task->scan.results(buffer, token, maximum);
        task->pages_changed();
        if (task->scan.state() == ScanState::blocked_on_output) {
            scheduler.schedule(task);
        }
        if (result.pages.empty() && !result.complete && result.token == token && wait.acquire()) {
            // 多路空分区长轮询会占满消费端的取页线程，阻塞已有数据的分区。
            // 高并发池把单次空等限制在一次取页重试间隔内，保留默认池和状态请求的等待语义。
            const auto timeout = std::chrono::milliseconds(http_threads > 8 ? 10 : 200);
            task->updated.wait_for(lock, timeout, [&] {
                result = task->scan.results(buffer, token, maximum);
                task->pages_changed();
                return !result.pages.empty() || result.complete || task->ended();
            });
        }
        const auto state = task->scan.state();
        lock.unlock();
        set_result_headers(response, task->instance_id, result.token, result.next_token,
                           result.complete && state != ScanState::aborted,
                           state == ScanState::failed || state == ScanState::aborted);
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
        task->pages_changed();
        if (task->scan.state() == ScanState::blocked_on_output) {
            scheduler.schedule(task);
        }
        response.status = 200;
    });
    server.Delete(route + "/results/:buffer", [&](const Request& request, Response& response) {
        const auto buffer = protocol::page_token(request.path_params.at("buffer"));
        if (buffer >= protocol::max_output_partitions) {
            response.status = 404;
            return;
        }
        auto task = lookup(request);
        if (!task && node) {
            const auto id = task_id(request);
            validate_task_id(id);
            const std::lock_guard<std::mutex> registry_lock(registry_mutex);
            if (const auto registered = tasks.find(id); registered != tasks.end()) {
                task = registered->second;
            } else {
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
                    pending = pending_tasks.emplace(id, PendingTask{new_instance(), now, {}}).first;
                }
                pending->second.expires = now + std::chrono::minutes(5);
                pending->second.closed_buffers.insert(buffer);
                response.status = 204;
                return;
            }
        }
        if (task) {
            // DELETE 204 确认关闭完成，原版 Trino 将其他状态视为失败。
            const std::lock_guard<std::mutex> lock(task->mutex);
            if (!task->scan.has_buffer(buffer)) {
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
        const bool abort = node && request.get_param_value("abort") != "false";
        auto task = lookup(request);
        if (!task && node) {
            const auto id = task_id(request);
            validate_task_id(id);
            const std::lock_guard<std::mutex> lock(registry_mutex);
            if (const auto registered = tasks.find(id); registered != tasks.end()) {
                task = registered->second;
            } else {
                prune_finished_tasks();
                if (tasks.size() >= retained_task_limit) {
                    rejections.reject(response, TaskHttpRejections::retained_tasks);
                    return;
                }
                // 与首个 POST 串行登记，保留预取已看到的实例 ID，迟到的更新只读取终态。
                const auto pending = pending_tasks.find(id);
                const auto instance = pending == pending_tasks.end() ? new_instance() : pending->second.instance;
                task = std::make_shared<TaskEntry>(id, instance, *node, port, node_memory, abort);
                tasks.emplace(id, task);
                if (pending != pending_tasks.end()) pending_tasks.erase(pending);
                respond(*task, response, false);
                return;
            }
        }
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
        task->record_control_heartbeat();
        if (!task->ended()) {
            task->scan.cancel(abort);
            task->changed();
        }
        task->record_control_heartbeat();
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
            expire_abandoned_tasks();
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
                bool announced = false;
                try {
                    announced = node->announce(port);
                    if (!announced) {
                        std::cerr << "Trino 484 rejected or did not receive the node announcement\n";
                    }
                } catch (const std::exception&) {
                    std::cerr << "Trino 484 node announcement failed\n";
                }
                const auto completed = Clock::now();
                constexpr auto interval_between_announcements = std::chrono::seconds(5);
                registration_deadline.store(announced ? completed + 3 * interval_between_announcements
                                                      : Clock::time_point::min());
                announce_at = completed + interval_between_announcements;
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
