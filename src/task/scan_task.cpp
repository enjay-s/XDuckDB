#include "task/scan_task.hpp"
#include "engine/duckdb_error.hpp"
#include "engine/expression_evaluator.hpp"
#include "engine/query_memory.hpp"

#include "duckdb.h"
#include "duckdb/main/capi/capi_internal.hpp"
#include "duckdb/storage/buffer_manager.hpp"
#include "exchange/bigint_partition.hpp"
#include "protocol/result_http.hpp"

#include <algorithm>
#include <charconv>
#include <exception>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace xduckdb::task {
namespace {

using Operation = plan::BigintScanPlan::Operation;
using RemoteMode = plan::RemoteProjectionPlan::Mode;
using Clock = std::chrono::steady_clock;
constexpr auto remote_retry_interval = std::chrono::milliseconds(25);

class ScopedElapsed {
public:
    explicit ScopedElapsed(std::chrono::nanoseconds& total) : total_(total) {}
    ~ScopedElapsed() { total_ += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_); }
    ScopedElapsed(const ScopedElapsed&) = delete;
    ScopedElapsed& operator=(const ScopedElapsed&) = delete;

private:
    std::chrono::nanoseconds& total_;
    const Clock::time_point start_ = Clock::now();
};

// 从 Trino Task ID 的 stage.partition 段生成稳定的唯一行号前缀。
// stage 最多 1024、partition 最多 16384；低 40 位留给 Task 内 row_id，因此单个 Task 最多生成 2^40 个 ID。
// 前缀只在同一 Task 的投影或去重 Join 输入中使用，不能替代跨 Task 的全局唯一 ID 分配协议。
std::uint64_t unique_id_prefix(std::string_view task)
{
    const auto first = task.find('.');
    const auto stage_end = first == std::string_view::npos ? first : task.find('.', first + 1);
    const auto partition_end = stage_end == std::string_view::npos ? stage_end : task.find('.', stage_end + 1);
    if (partition_end == std::string_view::npos) {
        throw std::invalid_argument("AssignUniqueId requires a valid Trino Task ID");
    }
    const auto number = [&](std::size_t start, std::size_t finish, std::uint64_t limit) {
        std::uint64_t value = 0;
        const auto parsed = std::from_chars(task.data() + start, task.data() + finish, value);
        if (parsed.ec != std::errc{} || parsed.ptr != task.data() + finish || value >= limit) {
            throw std::invalid_argument("Trino Task ID exceeds its unique ID range");
        }
        return value;
    };
    // stage 占用 bit54..63，partition 占用 bit40..53，bit0..39 保留给 Task 内 row_id。
    return (number(first + 1, stage_end, 1024) << 54) |
           (number(stage_end + 1, partition_end, 16384) << 40);
}

// 从首个 TaskUpdate 解码并绑定计划。输入视图只在调用内有效，返回的 BigintScanPlan 拥有长期需要的字符串和类型数据。
plan::BigintScanPlan read_plan(std::string_view first_update, std::string_view catalog_id, bool static_s3)
{
    // 这是 TaskUpdate 到 PlanFragment 的实际绑定入口。协议层先把 JSON 复制成自有
    // fragment 字符串，计划层随后在同一调用中完成根节点分派；不存在独立的 PlanParser 类。
    const auto update = protocol::decode_iceberg_task_update(first_update, catalog_id, static_s3);
    if (!update.fragment) {
        throw std::invalid_argument("The first Trino task update must carry a Fragment");
    }
    return plan::decode_bigint_scan_plan(*update.fragment, catalog_id);
}

// 按计划中的 Join 链、分组远端输入或单扫描源推导 split 归属节点；返回视图只指向长期 plan_。
std::vector<std::string_view> input_nodes(const plan::BigintScanPlan& plan)
{
    // 返回的 string_view 只指向长期 BigintScanPlan 中的节点名；调用方不能跨计划修改保存。
    if (!plan.grouped_remote_inputs.empty()) {
        std::vector<std::string_view> nodes;
        for (const auto& input : plan.grouped_remote_inputs) nodes.push_back(input.node);
        return nodes;
    }
    if (plan.joins.empty()) {
        if (plan.source.empty()) {
            return {};
        }
        return {plan.source};
    }
    std::vector<std::string_view> nodes{plan.joins.front().left.node, plan.joins.front().right.node};
    for (auto join = plan.joins.begin() + 1; join != plan.joins.end(); ++join) {
        nodes.emplace_back(join->previous_output_on_right ? join->left.node : join->right.node);
    }
    return nodes;
}

// 查找分组远端输入节点在计划中的槽位；节点不存在说明 TaskUpdate 的 source 与 Fragment 不匹配。
std::size_t grouped_remote_input(const plan::BigintScanPlan& plan, std::string_view node)
{
    const auto input = std::find_if(plan.grouped_remote_inputs.begin(), plan.grouped_remote_inputs.end(),
                                    [node](const auto& source) { return source.node == node; });
    if (input == plan.grouped_remote_inputs.end()) {
        throw std::invalid_argument("Unexpected Trino local exchange source node");
    }
    return input - plan.grouped_remote_inputs.begin();
}

// 收集 Task 需要接受 split 的全部源节点，并拒绝重复源，防止同一 Join 输入被错误登记两次。
std::unordered_set<std::string> split_sources(const plan::BigintScanPlan& plan)
{
    std::unordered_set<std::string> result;
    for (const auto name : input_nodes(plan)) {
        if (!result.emplace(name).second) {
            throw std::invalid_argument("Repeated Trino join pipeline split source");
        }
    }
    return result;
}

struct JoinSplitInput {
    const plan::JoinInput& binding;
    std::size_t index;
    bool left;
};

// 将 assignment 的 planNode 映射到 Join 链中的精确输入和索引；返回引用只在 plan 存活期内有效。
JoinSplitInput join_split_input(const plan::BigintScanPlan& plan, std::string_view name)
{
    // 按连续 Join 链的左右输入映射定位 binding。返回引用只在 plan 存活期内有效，
    // 调用方不得把 binding 指针或引用保存到 ScanTask 之外。
    for (std::size_t index = 0; index < plan.joins.size(); ++index) {
        const auto& join = plan.joins[index];
        if ((index == 0 || join.previous_output_on_right) && name == join.left.node) {
            return {join.left, index, true};
        }
        if (!join.previous_output_on_right && name == join.right.node) {
            return {join.right, index, false};
        }
    }
    throw std::invalid_argument("Unexpected join source node");
}

// 将 Iceberg split 的本地路径限制在配置 warehouse 内，并拒绝符号链接、父目录逃逸和非 Parquet 文件。
std::filesystem::path authorized_file(const std::filesystem::path& warehouse, const std::string& location)
{
    if (location.find('\0') != std::string::npos) {
        throw std::invalid_argument("Invalid Parquet split path");
    }
    constexpr std::string_view local_prefix = "local:///";
    const auto local = std::string_view(location).substr(0, local_prefix.size()) == local_prefix;
    const std::filesystem::path relative_path(local ? location.substr(local_prefix.size()) : location);
    if (local && (relative_path.empty() || relative_path.is_absolute())) {
        throw std::invalid_argument("Expected a Trino local warehouse-relative path");
    }
    const auto path = local ? warehouse / relative_path : relative_path;
    if (!path.is_absolute()) {
        throw std::invalid_argument("Expected an absolute Parquet file path");
    }
    const auto file = std::filesystem::canonical(path);
    const auto relative = file.lexically_relative(warehouse);
    if (relative.empty() || relative.begin()->string() == ".." || !std::filesystem::is_regular_file(file) ||
        file.extension() != ".parquet") {
        throw std::invalid_argument("Parquet split must refer to a file inside the fixture warehouse");
    }
    return file;
}

// 校验本地文件或 S3 前缀形式的 split 授权。S3 路径只做前缀和字符边界检查，实际对象权限由部署凭据负责。
void authorize_parquet(std::string& path, std::uint64_t file_size, const std::filesystem::path& warehouse,
                       std::string_view s3_prefix)
{
    if (path.compare(0, 5, "s3://") == 0) {
        const auto suffix = std::string_view(path).substr(std::min(path.size(), s3_prefix.size()));
        if (s3_prefix.empty() || path.compare(0, s3_prefix.size(), s3_prefix) != 0 ||
            suffix.empty() || suffix.find('\0') != std::string_view::npos ||
            suffix.find_first_of("?#%*[]\\") != std::string_view::npos ||
            suffix.front() == '/' || suffix.find("//") != std::string_view::npos ||
            suffix.compare(0, 3, "../") == 0 || suffix.find("/../") != std::string_view::npos ||
            suffix.compare(0, 2, "./") == 0 || suffix.find("/./") != std::string_view::npos ||
            suffix.size() < 8 || suffix.substr(suffix.size() - 8) != ".parquet") {
            throw std::invalid_argument("S3 Parquet split must be inside the configured warehouse prefix");
        }
        return;
    }
    const auto file = authorized_file(warehouse, path);
    if (file.string().find_first_of("*?[") != std::string::npos) {
        throw std::invalid_argument("Local Parquet path cannot contain glob characters");
    }
    if (std::filesystem::file_size(file) != file_size) {
        throw std::invalid_argument("Parquet file size differs from the Iceberg split");
    }
    path = file.string();
}

}

struct ScanTask::ScanConnection {
    explicit ScanConnection(duckdb_database database, QueryMemoryLimit memory_limit = {})
    {
        if (!database || duckdb_connect(database, &handle) != DuckDBSuccess) {
            throw std::runtime_error("Could not open a DuckDB operator connection");
        }
        try {
            engine::apply_connection_operator_memory_limit(handle, memory_limit.operator_bytes);
        } catch (...) {
            duckdb_disconnect(&handle);
            throw;
        }
    }
    ~ScanConnection() { duckdb_disconnect(&handle); }

    // 流式 UNION ALL 默认按输入顺序交付，两个分支会串行取数。只修改本 Task 的独立扫描连接。
    void allow_unordered_scan()
    {
        if (unordered) return;
        duckdb_result result{};
        if (duckdb_query(handle, "SET SESSION preserve_insertion_order = false", &result) != DuckDBSuccess) {
            const auto type = duckdb_result_error_type(&result);
            const auto* message = duckdb_result_error(&result);
            const std::string detail = message ? message : "";
            duckdb_destroy_result(&result);
            engine::check_duckdb_resource_error(type, detail.c_str(), "Parallel Parquet scan setting");
            throw std::runtime_error("Could not configure the Parquet scan connection");
        }
        duckdb_destroy_result(&result);
        unordered = true;
    }

    duckdb_connection handle = nullptr;
    bool unordered = false;
};

struct ScanTask::JoinExecution {
    JoinExecution(duckdb_connection primary, duckdb_database database, const plan::BigintJoinPlan& plan, bool first,
                  QueryMemoryLimit memory_limit)
        : connection(first ? nullptr : std::make_unique<ScanConnection>(database, memory_limit)),
          join(connection ? connection->handle : primary, plan) {}

    std::unique_ptr<ScanConnection> connection;
    BigintJoin join;
};

struct ScanTask::GroupedRemoteAggregation {
    GroupedRemoteAggregation(const plan::GroupedRemoteInput::LocalAggregation& plan, duckdb_database database,
                             QueryMemoryLimit memory_limit)
        : final(plan.final, database, memory_limit), partial(plan.partial, database, memory_limit) {}

    GroupedAggregation final;
    GroupedAggregation partial;
};

ScanTask::ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
                   std::string_view first_update, std::size_t buffer_bytes, std::string task_id, FetchRemote fetch,
                   std::string s3_prefix, duckdb_database database, bool scan_aggregation, bool final_aggregation,
                   bool join_pipeline, std::size_t hash_output_buffer_bytes, bool exchange_prefetch,
                   QueryMemoryLimit query_memory_limit, SplitQueueLimits split_queue_limits,
                   std::unordered_set<std::uint32_t> initial_closed_buffers)
    : connection_(connection), database_(database), query_memory_limit_(query_memory_limit),
      catalog_id_(std::move(catalog_id)),
      warehouse_(std::filesystem::canonical(warehouse)), plan_(read_plan(first_update, catalog_id_, !s3_prefix.empty())),
      splits_(split_sources(plan_), split_queue_limits), remaining_rows_(plan_.row_limit),
      task_id_(std::move(task_id)), fetch_(std::move(fetch)), s3_prefix_(std::move(s3_prefix)),
      exchange_prefetch_(exchange_prefetch), output_budget_(buffer_bytes)
{
    if (!connection_ || !std::filesystem::is_directory(warehouse_)) {
        throw std::invalid_argument("Expected a DuckDB connection and a fixture warehouse directory");
    }
    if ((!plan_.joins.empty() || !plan_.remote_fragment.empty() || plan_.remote_projection ||
         !plan_.grouped_remote_inputs.empty()) &&
        (!fetch_ || std::count(task_id_.begin(), task_id_.end(), '.') != 3)) {
        throw std::invalid_argument("RemoteSource requires a Trino node and task ID");
    }
    if (plan_.remote_projection && plan_.remote_projection->mode != RemoteMode::pass) {
        ordered_projection_ = std::make_unique<OrderedProjection>(*plan_.remote_projection, database_, query_memory_limit_);
    } else if (plan_.top_n_after_aggregation) {
        ordered_projection_ = std::make_unique<OrderedProjection>(*plan_.top_n_after_aggregation, nullptr, query_memory_limit_);
    }
    if (scan_aggregation) {
        scan_aggregation_plan_ = ScanAggregationPlan::bind(plan_);
        if (!scan_aggregation_plan_) parquet_filter_ = bind_parquet_filter(plan_);
    }
    if (final_aggregation) {
        final_aggregation_plan_ = FinalAggregationPlan::bind(plan_);
    }
    if (!plan_.join_input_projection.empty() || !plan_.output_projection.empty()) {
        unique_id_prefix_ = unique_id_prefix(task_id_);
    }
    if (join_pipeline) {
        join_pipeline_plan_ = JoinPipelinePlan::bind(
            plan_, scan_aggregation, static_cast<std::int64_t>(unique_id_prefix_), final_aggregation);
        if (join_pipeline_plan_ && parquet_filter_) parquet_filter_->output_channels = plan_.scan_output;
    }
    if (plan_.grouped_aggregation && !scan_aggregation_plan_ && !final_aggregation_plan_ &&
        (!join_pipeline_plan_ || !join_pipeline_plan_->partial_aggregation)) {
        grouped_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.grouped_aggregation, database_, query_memory_limit_);
        if (!plan_.constant_rows.empty()) {
            grouped_aggregation_->add_constants(plan_.constant_rows);
            plan_.constant_rows.clear();
        }
    }
    for (const auto& source : plan_.grouped_remote_inputs) {
        grouped_remote_aggregations_.push_back(source.aggregation
            ? std::make_unique<GroupedRemoteAggregation>(*source.aggregation, database_, query_memory_limit_) : nullptr);
    }
    if (plan_.upstream_aggregation && (!join_pipeline_plan_ || !join_pipeline_plan_->aggregate_input)) {
        upstream_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.upstream_aggregation, database_, query_memory_limit_);
    }
    if (plan_.intermediate_aggregation && (!join_pipeline_plan_ || !join_pipeline_plan_->partial_aggregation)) {
        intermediate_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.intermediate_aggregation, database_, query_memory_limit_);
        if (!plan_.finalize_local_aggregation || !grouped_aggregation_) {
            throw std::invalid_argument("Incomplete local aggregation pipeline");
        }
        finalize_local_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.finalize_local_aggregation, database_, query_memory_limit_);
    }
    if (!plan_.intermediate_aggregation && plan_.finalize_local_aggregation &&
        (!join_pipeline_plan_ || !join_pipeline_plan_->partial_aggregation)) {
        // SINGLE 聚合直接消费 Join 原始行，之后进入外层 PARTIAL 聚合；该链没有
        // PARTIAL/INTERMEDIATE 状态层，不能要求 intermediate_aggregation 存在。
        if (!grouped_aggregation_) {
            throw std::invalid_argument("Incomplete raw single aggregation pipeline");
        }
        finalize_local_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.finalize_local_aggregation, database_, query_memory_limit_);
    }
    if (plan_.broadcast) {
        broadcast_.emplace(buffer_bytes);
    }
    if (!plan_.joins.empty() && !plan_.columns.empty()) {
        // Parquet 流与 Join 临时表分别使用独立连接，append 不会中断扫描结果。
        scan_connection_ = std::make_unique<ScanConnection>(database, query_memory_limit_);
    }
    if (!join_pipeline_plan_) joins_.resize(plan_.joins.size());
    const auto partitions = plan_.buckets.empty() ? 1 : *std::max_element(plan_.buckets.begin(), plan_.buckets.end()) + 1;
    const auto page_limit = plan_.round_robin ? buffer_bytes : buffer_bytes / partitions;
    // HASH 可以保留更多待确认的页，单页大小继续遵循原有分区和 HTTP 上限。
    const auto capacity = plan_.round_robin || plan_.buckets.empty() || hash_output_buffer_bytes == 0
        ? page_limit : hash_output_buffer_bytes / partitions;
    closed_tokens_.reserve(partitions);
    if (!plan_.broadcast && !plan_.round_robin) {
        timing_.partition_first_output.resize(partitions);
        timing_.partition_acknowledgements.resize(partitions);
    }
    for (std::uint32_t partition = 0; partition < partitions; ++partition) {
        results_.push_back(std::make_unique<Output>(capacity, page_limit));
    }
    update(first_update);
    if (broadcast_) {
        // BroadcastBuffer 的消费者由首包 outputIds 登记；先应用配置，再关闭早到 DELETE
        // 指定的消费者，使关闭意图与后续普通 DELETE 走同一条状态路径。
        for (const auto partition : initial_closed_buffers) {
            if (partition < protocol::max_output_partitions && broadcast_->has_consumer(partition)) {
                broadcast_->close(partition);
            }
        }
        settle_broadcast();
    } else {
        for (const auto partition : initial_closed_buffers) {
            if (partition < partitions) {
                finish_results(partition);
            }
        }
    }
}

ScanTask::ScanTask(ScanState state)
    : connection_(nullptr), database_(nullptr), splits_({}),
      closed_tokens_(protocol::max_output_partitions, 0), exchange_prefetch_(false),
      output_budget_(0), state_(state)
{
    splits_.cancel();
}

ScanTask::~ScanTask() = default;

// 返回当前 Task 的 split 源节点，供 HTTP 诊断和 timing 聚合使用；调用方需遵守头文件中的锁和生命周期约定。
std::vector<std::string_view> ScanTask::sources() const
{
    return input_nodes(plan_);
}

// 按原生 Task 当前实际持有的 split 工作项生成 Trino 调度反馈。
// local_splits_ 是已从公共队列弹出、但尚未交给 Parquet/聚合执行器的本地 split；
// active_local_splits_ 计入同一条查询正在读取的所有 split。remotes_ 是已弹出并等待、
// 重试或正在取页的远端 split。remote_response_/prefetched_response_ 会从 remotes_
// 移出，因此分别补算为 running，避免网络 I/O 期间漏计。
ScanTask::SplitSchedulerSnapshot ScanTask::split_scheduler_snapshot() const
{
    const auto queue_snapshot = splits_.snapshot();
    std::int64_t waiting_local_weight = 0;
    for (const auto& split : local_splits_) {
        waiting_local_weight = protocol::accumulate_split_weight(waiting_local_weight, split.weight);
    }
    std::int64_t running_weight = active_local_weight_;
    for (const auto& remote : remotes_) {
        running_weight = protocol::accumulate_split_weight(running_weight, remote.split.weight);
    }
    if (remote_response_) {
        running_weight = protocol::accumulate_split_weight(
            running_weight, remote_response_->input.split.weight);
    }
    if (prefetched_response_) {
        running_weight = protocol::accumulate_split_weight(
            running_weight, prefetched_response_->input.split.weight);
    }
    const std::int64_t queued_drivers = static_cast<std::int64_t>(queue_snapshot.queued + local_splits_.size());
    const std::int64_t running_drivers = active_local_splits_ + static_cast<std::int64_t>(remotes_.size()) +
        (remote_response_ ? 1 : 0) + (prefetched_response_ ? 1 : 0);
    const auto queued_weight = protocol::accumulate_split_weight(
        queue_snapshot.queued_weight, waiting_local_weight);
    return {queued_drivers, running_drivers, queued_weight, running_weight};
}

// 惰性创建指定 Join 执行对象。调用方持有 Task 状态锁，索引必须来自已绑定计划且不能在 Task 外保存引用。
BigintJoin& ScanTask::join_at(std::size_t index)
{
    auto& execution = joins_.at(index);
    if (!execution) {
        execution = std::make_unique<JoinExecution>(connection_, database_, plan_.joins[index], index == 0,
                                                    query_memory_limit_);
    }
    return execution->join;
}

// TaskUpdate 必须先验证输出缓冲与当前 Fragment 的分区合同，再解码 Split。
// RemoteSplit 的 producer query/stage 和 buffer 还要与消费者 partition 对齐；
// 所有校验通过后才由 SplitQueue 原子提交，最后更新版本化 BroadcastBuffer。
// 后续更新只追加 split 和缓冲配置，不会重新绑定已经建立的 Fragment。
void ScanTask::update(std::string_view request)
{
    const auto buffers = protocol::decode_output_buffers(request);
    if (broadcast_) {
        broadcast_->validate_update(buffers);
    } else {
        const auto type = plan_.round_robin ? protocol::OutputBuffers::Type::arbitrary
                                            : protocol::OutputBuffers::Type::partitioned;
        if (buffers.type != type || buffers.consumers.count() != results_.size() + closed_tokens_.size()) {
            throw std::invalid_argument("Task output buffers do not match the fragment partitioning");
        }
    }
    const auto update = protocol::decode_iceberg_task_update(request, catalog_id_, !s3_prefix_.empty());
    const auto query = task_id_.substr(0, task_id_.find('.'));
    for (const auto& assignment : update.assignments) {
        std::string_view fragment = plan_.remote_fragment;
        const std::vector<std::string>* sources = plan_.remote_projection ? &plan_.remote_projection->fragments : nullptr;
        if (!plan_.joins.empty()) {
            fragment = join_split_input(plan_, assignment.plan_node).binding.fragment;
        } else if (!plan_.grouped_remote_inputs.empty()) {
            sources = &plan_.grouped_remote_inputs[grouped_remote_input(plan_, assignment.plan_node)].fragments;
        }
        const auto producer_prefix = query + "." + std::string(fragment) + ".";
        for (const auto& split : assignment.splits) {
            const auto remote = std::get_if<protocol::RemoteSplit>(&split);
            const bool remote_assigned = !fragment.empty() || sources;
            if ((remote != nullptr) != remote_assigned) {
                throw std::invalid_argument("Task split does not match its plan source");
            }
            if (remote) {
                const auto producer = std::string_view(remote->producer);
                const auto stage_start = producer.find('.') + 1;
                const auto stage_end_in_producer = producer.find('.', stage_start);
                const auto producer_stage = producer.substr(stage_start, stage_end_in_producer - stage_start);
                const bool matched = sources
                    ? producer.substr(0, stage_start) == query + "." &&
                        stage_end_in_producer != std::string_view::npos &&
                        std::find(sources->begin(), sources->end(), producer_stage) != sources->end()
                    : producer.substr(0, producer_prefix.size()) == producer_prefix;
                if (!matched) {
                    throw std::invalid_argument("Task split does not match its plan source");
                }
                const auto partition_end = task_id_.rfind('.');
                const auto stage_end = task_id_.rfind('.', partition_end - 1);
                const auto partition = task_id_.substr(stage_end + 1, partition_end - stage_end - 1);
                if (partition != std::to_string(remote->buffer)) {
                    throw std::invalid_argument("RemoteSplit output buffer differs from the consumer partition");
                }
            }
        }
    }
    splits_.apply(update);
    if (broadcast_) {
        broadcast_->configure(buffers);
        if (state_ == ScanState::draining) {
            settle_broadcast();
        }
    }
}

// 在广播消费者全部排空后结束 Task；若生产尚未完成则进入 canceled，避免在仍有输入时提前宣告成功。
void ScanTask::settle_broadcast()
{
    if (broadcast_->drained()) {
        const bool produced_all = state_ == ScanState::draining;
        release();
        state_ = produced_all ? ScanState::finished : ScanState::canceled;
    }
}

bool ScanTask::has_buffer(std::uint32_t partition) const
{
    return broadcast_ ? broadcast_->has_consumer(partition)
                      : partition < results_.size() || partition < closed_tokens_.size();
}

const char* ScanTask::output_buffer_type() const
{
    return broadcast_ ? "BROADCAST" : plan_.round_robin ? "ARBITRARY" : "PARTITIONED";
}

void ScanTask::sum_rows(const protocol::BigintColumn& rows)
{
    for (const auto value : rows) {
        add_sum(sum_, value);
    }
}

void ScanTask::add_sum(std::optional<std::int64_t>& sum, std::optional<std::int64_t> value)
{
    if (value) {
        std::int64_t next;
        if (__builtin_add_overflow(sum.value_or(0), *value, &next)) {
            numeric_overflow_ = true;
            throw std::overflow_error("Trino BIGINT sum overflow");
        }
        sum = next;
    }
}

void ScanTask::group_rows(const protocol::BigintPage& page)
{
    for (std::size_t row = 0; row < page[0].size(); ++row) {
        add_sum(groups_[page[0][row]], page[1][row]);
        if (groups_.size() > 262144) {
            throw ResourceLimitExceeded("Trino BIGINT grouped sum exceeds the 262144-key limit");
        }
    }
}

void ScanTask::publish_groups()
{
    protocol::BigintPage page(2);
    for (std::size_t count = 0; count < 1024 && !groups_.empty(); ++count) {
        const auto it = groups_.begin();
        page[0].push_back(it->first);
        page[1].push_back(it->second);
        groups_.erase(it);
    }
    publish_rows(page);
}

std::deque<ScanTask::RemoteInput>::iterator ScanTask::next_remote()
{
    // 选择当前确实需要输入且已到重试时间的远端游标。等待中的 Join source、
    // 已物化广播或 OrderedProjection 已登记的生产者不会重复占用取页线程。
    const auto needed = [&](const RemoteInput& input) {
        if (join_pipeline_) return join_pipeline_->source(join_channel(input)).waiting();
        if (broadcast_connection_) return join_pipeline_plan_->materializes(join_channel(input));
        if (plan_.remote_projection && ordered_projection_) return ordered_projection_->needs_input(input.split.producer);
        return true;
    };
    auto earliest = remotes_.end();
    const auto now = Clock::now();
    for (auto input = remotes_.begin(); input != remotes_.end(); ++input) {
        if (!needed(*input)) continue;
        if (input->retry_at <= now) return input;
        if (earliest == remotes_.end() || input->retry_at < earliest->retry_at) earliest = input;
    }
    return earliest;
}

std::chrono::milliseconds ScanTask::remote_retry_delay()
{
    const auto next = next_remote();
    if (next == remotes_.end()) return {};
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(next->retry_at - Clock::now());
    return std::max(std::chrono::milliseconds::zero(), remaining);
}

std::deque<ScanTask::RemoteInput>::iterator ScanTask::next_prefetch()
{
    const auto now = Clock::now();
    if (!exchange_prefetch_ || !join_pipeline_ || prefetched_response_ || prefetch_channel_ ||
        now < prefetch_retry_at_) {
        return remotes_.end();
    }
    return std::find_if(remotes_.begin(), remotes_.end(), [&](const auto& input) {
        const auto channel = join_channel(input);
        const auto& source = join_pipeline_plan_->sources[channel];
        return input.retry_at <= now && !source.broadcast && !join_pipeline_->source(channel).waiting();
    });
}

bool ScanTask::can_prefetch()
{
    return next_prefetch() != remotes_.end();
}

std::size_t ScanTask::join_channel(const RemoteInput& input)
{
    return input.join_index == 0 ? (input.left ? 0 : 1) : input.join_index + 1;
}

std::optional<std::size_t> ScanTask::register_exchange_input(const protocol::RemoteSplit& input)
{
    const auto existing = std::find_if(timing_.inputs.begin(), timing_.inputs.end(), [&](const auto& timing) {
        return timing.producer == input.producer && timing.buffer == input.buffer;
    });
    if (existing != timing_.inputs.end()) return existing - timing_.inputs.begin();
    if (timing_.inputs.size() == max_timed_exchange_inputs) {
        timing_.inputs_truncated = true;
        return std::nullopt;
    }
    timing_.inputs.push_back({input.producer, input.buffer, Clock::now(), {}, {}, {}, {}, {}});
    return timing_.inputs.size() - 1;
}

ScanTask::RemoteResponse ScanTask::fetch_input(std::deque<RemoteInput>::iterator input, TaskTime& started,
                                              std::unique_lock<std::mutex>& state_lock)
{
    // 先把游标从 remotes_ 移到 RemoteResponse，再释放 Task 锁执行阻塞 HTTP。
    // 异常也被捕获并跨锁带回，由 consume_remote() 在重新持锁后统一分类。
    RemoteResponse result{};
    result.input = std::move(*input);
    remotes_.erase(input);
    ++timing_.fetch_attempts;
    const auto request_start = Clock::now();
    started = request_start;
    if (result.input.timing_index) {
        auto& timing = timing_.inputs[*result.input.timing_index];
        if (!timing.first_request) timing.first_request = started;
    }
    state_lock.unlock();
    try {
        result.fetch = fetch_(result.input.split, result.input.token, result.input.instance);
    } catch (...) {
        result.failure = std::current_exception();
    }
    result.fetched_at = Clock::now();
    // 成功空页的长轮询已消耗部分间隔，按两次 GET 的起点限速。传输失败仍从失败后退避。
    if (result.fetch.page && !result.fetch.page->complete && result.fetch.page->body.empty()) {
        result.input.retry_at = request_start + remote_retry_interval;
    }
    state_lock.lock();
    return result;
}

void ScanTask::finish_fetch(const RemoteResponse& result, TaskTime& started)
{
    // 只汇总本次 HTTP 墙钟和首响应时间；空轮询和失败不记录 first_response。
    const auto fetched_at = *result.fetched_at;
    timing_.fetch += std::chrono::duration_cast<std::chrono::nanoseconds>(fetched_at - *started);
    started.reset();
    if (result.input.timing_index && result.fetch.page && !result.fetch.page->body.empty()) {
        auto& timing = timing_.inputs[*result.input.timing_index];
        if (!timing.first_response) timing.first_response = fetched_at;
    }
}

void ScanTask::fetch_remote_page(std::unique_lock<std::mutex>& state_lock)
{
    // 调用方必须持有 Task 状态锁；fetch_input() 会在网络等待期间释放它。
    // 只有 Task 仍处于 ready_for_remote 时才接收响应，停机或状态已变化的响应直接丢弃。
    const auto next = next_remote();
    if (next == remotes_.end()) {
        state_ = ScanState::running;
        return;
    }
    if (next->retry_at > Clock::now()) return;
    auto result = fetch_input(next, timing_.fetch_started, state_lock);
    if (state_ == ScanState::ready_for_remote) {
        finish_fetch(result, timing_.fetch_started);
        remote_response_.emplace(std::move(result));
        state_ = ScanState::running;
    }
}

void ScanTask::prefetch_remote_page(std::unique_lock<std::mutex>& state_lock)
{
    // 预取只允许一个未消费响应。空页立即回到重试队列，完整页保留原 token，
    // 直到对应 Join source 真正消费后才推进游标。
    const auto next = next_prefetch();
    if (next == remotes_.end()) return;
    prefetch_channel_ = join_channel(*next);
    auto result = fetch_input(next, timing_.prefetch_started, state_lock);
    prefetch_channel_.reset();
    if (terminal(state_)) return;
    finish_fetch(result, timing_.prefetch_started);
    const auto& page = result.fetch.page;
    if (page && page->body.empty() && !page->complete && !result.failure) {
        ++timing_.fetch_empty;
        result.input.instance = page->instance;
        result.input.transport_failure_since.reset();
        prefetch_retry_at_ = result.input.retry_at;
        remotes_.push_back(std::move(result.input));
    } else {
        // 保留原 token，等页交给等待的输入后才发出下一次 GET。
        prefetched_response_.emplace(std::move(result));
    }
}

// 消费一个已完成的远端页响应。空 204 和传输失败都保留原 token 后重新入队；
// 传输失败时可切换到 retry instance，连续 30 秒无成功响应才转成 Exchange timeout。
// 只有页已写入对应 stream/算子，或完成投影解码并进入本地输出后，才推进 token。
ScanState ScanTask::consume_remote()
{
    auto result = std::move(*remote_response_);
    remote_response_.reset();
    auto& input = result.input;
    auto& response = result.fetch.page;
    if (result.failure) {
        std::rethrow_exception(result.failure);
    }
    if (!response || (response->body.empty() && !response->complete)) {
        if (response) {
            // 空 204 表示生产者仍可通信。阻塞聚合或排序可能长时间没有页可发。
            ++timing_.fetch_empty;
            input.instance = response->instance;
            input.transport_failure_since.reset();
        } else {
            ++timing_.fetch_retries;
            if (!result.fetch.retry_instance.empty()) {
                input.instance = std::move(result.fetch.retry_instance);
            }
            const auto now = std::chrono::steady_clock::now();
            if (!input.transport_failure_since) {
                input.transport_failure_since = now;
            } else if (now - *input.transport_failure_since >= std::chrono::seconds(30)) {
                exchange_timeout_ = "Trino RemoteSource did not respond successfully for 30 seconds. Producer " +
                    input.split.producer + ", buffer " + std::to_string(input.split.buffer) +
                    ", token " + std::to_string(input.token) + ". Last error: " + result.fetch.retry_reason;
                throw std::runtime_error(exchange_timeout_);
            }
        }
        if (!response) input.retry_at = Clock::now() + remote_retry_interval;
        remotes_.push_back(std::move(input));
        return ScanState::running;
    }
    const auto body_size = response->body.size();
    if (body_size != 0) {
        timing_.last_input = Clock::now();
        if (!timing_.first_input) timing_.first_input = timing_.last_input;
        if (input.timing_index) {
            auto& timing = timing_.inputs[*input.timing_index];
            timing.last_input = timing_.last_input;
            if (!timing.first_input) timing.first_input = timing.last_input;
        }
    } else if (response->complete && input.timing_index) {
        timing_.inputs[*input.timing_index].eos = Clock::now();
    }
    const auto* group = input.grouped_input ? &plan_.grouped_remote_inputs[*input.grouped_input] : nullptr;
    if (auto* stream = remote_pipeline_ ? &remote_pipeline_->input()
                     : join_pipeline_ ? &join_pipeline_->source(join_channel(input)) : nullptr) {
        if (body_size != 0) {
            remote_bytes_ += body_size;
            stream->push(std::move(response->body), response->next_token - input.token, group ? &group->projection : nullptr);
            record_remote_input(input, *response, body_size);
        }
        if (!response->complete) {
            input.instance = response->instance;
            input.token = response->next_token;
            input.transport_failure_since.reset();
            remotes_.push_back(std::move(input));
        }
        return ScanState::running;
    }
    const auto pages = response->body.empty() ? std::vector<std::string_view>{}
                                             : protocol::split_serialized_pages(response->body);
    if (response->next_token - input.token != pages.size()) {
        throw std::runtime_error("Trino RemoteSource token differs from the page count");
    }
    for (const auto bytes : pages) {
        if (remaining_rows_ && *remaining_rows_ == 0) break;
        if (plan_.remote_projection) {
            if (ordered_projection_) {
                ordered_projection_->append(input.split.producer, bytes);
            } else {
                auto columns = protocol::decode_projection(bytes);
                protocol::require_projection_layout(columns, plan_.remote_projection->layout);
                const auto count = std::visit([](const auto& values) { return values.size(); }, columns.front());
                protocol::ProjectionPage projected;
                for (const auto channel : plan_.remote_projection->output_channels) {
                    projected.push_back(columns[channel]);
                }
                publish_projection({std::move(projected), count});
            }
            continue;
        }
        if (plan_.operation == Operation::final_decimal_sum) {
            decimal_sum_.merge(bytes);
            continue;
        }
        if (upstream_aggregation_ && (plan_.joins.empty() ||
            (input.join_index == 0 && input.left != plan_.aggregate_join_right))) {
            upstream_aggregation_->merge(bytes);
            continue;
        }
        if (grouped_aggregation_ && plan_.joins.empty()) {
            if (group && group->aggregation) {
                grouped_remote_aggregations_[*input.grouped_input]->final.merge(bytes);
            } else if (group) {
                auto columns = group->projection.decode(bytes);
                const auto count = std::visit([](const auto& values) { return values.size(); }, columns.front());
                grouped_aggregation_->add({std::move(columns), count});
            } else {
                grouped_aggregation_->merge(bytes);
            }
            continue;
        }
        if (!plan_.joins.empty()) {
            auto columns = protocol::decode_projection(bytes);
            if (broadcast_connection_) {
                const auto channel = join_channel(input);
                const auto& source = join_pipeline_plan_->sources.at(channel);
                protocol::require_projection_layout(columns, source.layout);
                if (source.keys.empty()) {
                    const auto rows = std::visit([](const auto& column) { return column.size(); }, columns.front());
                    if (rows > 1 || (rows == 1 && scalar_broadcast_seen_.at(channel))) {
                        throw std::invalid_argument("Trino CROSS JOIN requires a scalar right input");
                    }
                    if (rows == 1) scalar_broadcast_seen_[channel] = true;
                }
                broadcast_inputs_.at(channel)->append(columns);
                if (channel == 1 && join_pipeline_plan_->probe_key) {
                    materialized_keys_.append(std::get<protocol::BigintColumn>(columns.at(source.keys.front())));
                }
            } else if (join_pipeline_plan_) {
                // DuckDB 已结束，仍验证并确认所有上游页，让生产者正常结束。
                protocol::require_projection_layout(columns, join_pipeline_plan_->sources.at(join_channel(input)).layout);
            } else {
                join_at(input.join_index).append(input.left, columns);
            }
            continue;
        }
        const auto page = protocol::decode_bigint_columns(bytes);
        const auto required = plan_.operation == Operation::final_group_sum ? 2 : 1;
        if (page.size() != required) {
            throw std::invalid_argument("RemoteSource BIGINT channel count differs from the fragment");
        }
        if (plan_.operation == Operation::final_group_sum) {
            group_rows(page);
        } else if (plan_.operation == Operation::final_sum) {
            sum_rows(page.front());
        } else {
            publish_rows(page);
        }
    }
    remote_bytes_ += body_size;
    record_remote_input(input, *response, body_size);
    if (!response->complete) {
        input.instance = response->instance;
        input.token = response->next_token;
        input.transport_failure_since.reset();
        remotes_.push_back(std::move(input));
    } else if (ordered_projection_) {
        ordered_projection_->finish(input.split.producer);
    }
    return ScanState::running;
}

void ScanTask::record_remote_input(const RemoteInput& input, const RemotePage& response, std::size_t body_size)
{
    if (input.timing_index && body_size != 0) {
        auto& timing = timing_.inputs[*input.timing_index];
        timing.accepted_bytes += body_size - protocol::serialized_pages_header_bytes;
        timing.accepted_pages += response.next_token - input.token;
    }
}

void ScanTask::consume_bigint_scan(const protocol::BigintPage& page)
{
    if (plan_.operation == Operation::partial_sum) {
        sum_rows(page.front());
    } else if (plan_.operation == Operation::partial_group_sum) {
        group_rows(page);
    } else {
        publish_rows(page);
    }
}

iceberg::ProjectedRows ScanTask::filter_rows(const iceberg::ProjectedRows& rows,
                                            const std::optional<plan::ScalarExpression>& filter,
                                            const std::vector<plan::ScanDomain>& constraints,
                                            const std::vector<std::size_t>& channels)
{
    // 过滤只复制行索引和固定宽度值；VARCHAR 列仍可能是指向 rows 或 DuckDB chunk 的视图。
    // 因此返回值必须在源 rows 存活期内编码或复制，不能跨 step 保存。
    std::vector<std::size_t> selected;
    selected.reserve(rows.count);
    for (std::size_t row = 0; row < rows.count; ++row) {
        if (engine::matches_scan(filter, constraints, rows.columns, row)) {
            selected.push_back(row);
        }
    }
    protocol::ProjectionPage output;
    const auto width = channels.empty() ? rows.columns.size() : channels.size();
    output.reserve(width);
    for (std::size_t index = 0; index < width; ++index) {
        const auto channel = channels.empty() ? index : channels[index];
        output.push_back(std::visit([&](const auto& values) -> protocol::ProjectionColumn {
            std::decay_t<decltype(values)> column;
            column.reserve(selected.size());
            for (const auto row : selected) {
                column.push_back(values[row]);
            }
            return column;
        }, rows.columns[channel]));
    }
    return {std::move(output), selected.size()};
}

iceberg::ProjectedRows ScanTask::filter_scan(const iceberg::ProjectedRows& rows) const
{
    // 绑定成功表示整组扫描谓词已执行。仍按计划投影，允许重复列和重排。
    if (parquet_filter_) {
        if (plan_.scan_output.empty()) return rows;
        protocol::ProjectionPage output;
        output.reserve(plan_.scan_output.size());
        for (const auto channel : plan_.scan_output) output.push_back(rows.columns.at(channel));
        return {std::move(output), rows.count};
    }
    return filter_rows(rows, plan_.scan_filter, plan_.scan_constraints, plan_.scan_output);
}

iceberg::ProjectedRows ScanTask::project_rows(const iceberg::ProjectedRows& rows,
                                             const std::vector<plan::ProjectionBinding>& bindings)
{
    // 直通 channel 会复制 Variant 但不复制 VARCHAR 载荷。表达式求值同样可能返回输入视图，
    // 调用方必须在当前 chunk 生命周期内完成 Trino Page 编码。
    using namespace protocol;
    using plan::ScalarExpression;
    ProjectionPage columns;
    for (const auto& binding : bindings) {
        auto column = empty_column(binding.type);
        if (!binding.expression) {
            if (rows.count > unique_row_id_limit - next_unique_id_) {
                throw std::overflow_error("Trino unique row ID overflow");
            }
            auto& output = std::get<BigintColumn>(column);
            for (std::size_t row = 0; row < rows.count; ++row) {
                const auto id = unique_id_prefix_ | next_unique_id_++;
                output.emplace_back(static_cast<std::int64_t>(id));
            }
        } else if (binding.expression->operation == ScalarExpression::Op::input) {
            column = rows.columns.at(binding.expression->channel);
        } else {
            std::visit([&](auto& output) {
                using Value = typename std::decay_t<decltype(output)>::value_type::value_type;
                output.reserve(rows.count);
                for (std::size_t row = 0; row < rows.count; ++row) {
                    const auto value = engine::evaluate_expression(*binding.expression, rows.columns, row);
                    if (std::holds_alternative<std::monostate>(value)) {
                        output.emplace_back(std::nullopt);
                    } else if constexpr (std::is_same_v<Value, std::string_view> || std::is_same_v<Value, Int128>) {
                        output.emplace_back(std::get<Value>(value));
                    } else {
                        const auto number = engine::narrow_numeric(std::get<Int128>(value));
                        output.emplace_back(static_cast<Value>(number));
                    }
                }
            }, column);
        }
        columns.push_back(std::move(column));
    }
    return {std::move(columns), rows.count};
}

void ScanTask::publish_rows(const protocol::BigintPage& page)
{
    // 先按单页行数上限切片，再写入 Output.pending。pending 中的字节拥有独立内存，
    // 但尚未计入 ResultBuffer 的未确认字节预算；flush_pages() 成功入队后才转移所有权。
    const ScopedElapsed elapsed{timing_.partition_encode};
    const auto& rows = page.front();
    if (rows.empty()) {
        return;
    }
    const auto append = [this](Output& output, const protocol::BigintPage& chunk) {
        output.pending.push_back({protocol::encode_bigint_columns(chunk), chunk.front().size()});
        pending_ = true;
    };
    // LONG_ARRAY 头部、有效位图和 8 字节值的保守上界。
    const auto overhead = 16 + 32 * page.size();
    const auto limit = results_.front()->limit;
    if (limit < overhead + 9 * page.size()) {
        throw std::invalid_argument("BIGINT row cannot fit in the Trino result buffer");
    }
    const auto max_rows = (limit - overhead) / (9 * page.size());
    const bool partial_distinct = plan_.operation == Operation::partial_distinct;
    const bool distinct = partial_distinct || plan_.operation == Operation::final_distinct;
    if (plan_.buckets.empty() && !distinct && rows.size() <= max_rows) {
        if (!results_.front()->closed) {
            append(*results_.front(), page);
        }
        return;
    }
    std::vector<protocol::BigintPage> partitions(results_.size(), protocol::BigintPage(page.size()));
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const auto value = page[plan_.hash_channel][row];
        if (distinct) {
            if (partial_distinct && distinct_.size() == 262144) {
                // PARTIAL 已把键送入输出。重置本地去重窗口，FINAL 仍负责全局去重。
                distinct_.clear();
            }
            if (!distinct_.insert(value).second) {
                continue;
            }
            if (distinct_.size() > 262144) {
                throw ResourceLimitExceeded("Trino BIGINT DISTINCT exceeds the 262144-key limit");
            }
        }
        const auto partition = plan_.buckets.empty() ? 0 : exchange::bigint_partition(value, plan_.buckets);
        if (!results_[partition]->closed) {
            auto& chunk = partitions[partition];
            for (std::size_t channel = 0; channel < page.size(); ++channel) {
                chunk[channel].push_back(page[channel][row]);
            }
            if (chunk.front().size() == max_rows) {
                append(*results_[partition], chunk);
                for (auto& column : chunk) {
                    column.clear();
                }
            }
        }
    }
    for (std::size_t partition = 0; partition < partitions.size(); ++partition) {
        if (!partitions[partition].front().empty()) {
            append(*results_[partition], partitions[partition]);
        }
    }
}

void ScanTask::record_first_output(TaskTime* partition)
{
    if (!timing_.first_output || (partition && !*partition)) {
        const auto published = Clock::now();
        if (!timing_.first_output) timing_.first_output = published;
        if (partition) *partition = published;
    }
}

bool ScanTask::flush_pages()
{
    // 把所有 pending 编码页转移到 ResultBuffer 或 BroadcastBuffer。
    // 容量不足时保留队首页并返回 false，ScanTask 进入 blocked_on_output 后重试。
    if (broadcast_) {
        auto& queue = results_.front()->pending;
        while (!queue.empty()) {
            auto& page = queue.front();
            const auto size = page.bytes.size();
            if (!broadcast_->push(page.bytes)) {
                return false;
            }
            record_first_output(nullptr);
            output_bytes_ += size;
            output_rows_ += page.rows;
            queue.pop_front();
        }
        pending_ = false;
        return true;
    }
    if (plan_.round_robin) {
        pending_ = buffered_bytes() >= output_budget_;
        return !pending_;
    }
    pending_ = false;
    for (std::size_t partition = 0; partition < results_.size(); ++partition) {
        auto& output = results_[partition];
        while (!output->pending.empty()) {
            const auto& page = output->pending.front();
            if (!output->buffer.try_push(page.bytes)) {
                pending_ = true;
                break;
            }
            record_first_output(&timing_.partition_first_output[partition]);
            output_bytes_ += page.bytes.size();
            output_rows_ += page.rows;
            output->pending.pop_front();
        }
    }
    return !pending_;
}

void ScanTask::publish_projection(const iceberg::ProjectedRows& rows)
{
    // 按输出分区和单页字节上限编码。rows 中的 VARCHAR 视图只在本次编码期间有效，
    // encode_projection() 生成的 bytes 是长期拥有的 Page 载荷。
    const ScopedElapsed elapsed{timing_.partition_encode};
    auto row_count = rows.count;
    if (remaining_rows_) {
        row_count = static_cast<std::size_t>(std::min<std::uint64_t>(*remaining_rows_, row_count));
        *remaining_rows_ -= row_count;
    }
    std::vector<std::vector<std::size_t>> partitions(plan_.round_robin ? 1 : results_.size());
    for (std::size_t row = 0; row < row_count; ++row) {
        std::uint32_t partition = 0;
        if (!plan_.round_robin && !plan_.buckets.empty()) {
            partition = exchange::hash_partition(rows.columns, row, plan_.hash_channels, plan_.buckets);
        }
        if (plan_.round_robin || !results_[partition]->closed) {
            partitions[partition].push_back(row);
        }
    }
    for (std::size_t partition = 0; partition < partitions.size(); ++partition) {
        const auto& indices = partitions[partition];
        if (indices.empty()) {
            continue;
        }
        auto& output = *results_[partition];
        const auto overhead = 16 + 40 * rows.columns.size();
        auto bytes = overhead;
        std::size_t begin = 0;
        const auto publish = [&](std::size_t end) {
            const auto count = end - begin;
            // 先按字节预算切页，再按列收集分区行。整批发往同一分区时直接编码源列。
            protocol::ProjectionPage selected;
            if (count != rows.count) {
                selected.reserve(rows.columns.size());
                for (const auto& column : rows.columns) {
                    selected.push_back(std::visit([&](const auto& values) -> protocol::ProjectionColumn {
                        std::decay_t<decltype(values)> part;
                        part.reserve(count);
                        for (auto i = begin; i < end; ++i) part.push_back(values[indices[i]]);
                        return part;
                    }, column));
                }
            }
            auto encoded = protocol::encode_projection(count == rows.count ? rows.columns : selected, count);
            if (plan_.round_robin) {
                arbitrary_bytes_ += encoded.size();
                output_bytes_ += encoded.size();
                output_rows_ += count;
                arbitrary_pages_.push_back({std::move(encoded), count});
                record_first_output(nullptr);
            } else {
                output.pending.push_back({std::move(encoded), count});
            }
            pending_ = true;
        };
        const bool variable = std::any_of(rows.columns.begin(), rows.columns.end(), [](const auto& column) {
            return std::holds_alternative<protocol::VarcharColumn>(column);
        });
        const auto width = variable ? 0 : protocol::projection_row_bytes(rows.columns, indices.front());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            const auto size = variable ? protocol::projection_row_bytes(rows.columns, indices[i]) : width;
            if (overhead > output.limit || size > output.limit - overhead) {
                throw std::invalid_argument("Trino projection row exceeds the output buffer");
            }
            if (size > output.limit - bytes) {
                publish(i);
                begin = i;
                bytes = overhead;
            }
            bytes += size;
        }
        publish(indices.size());
    }
}

bool ScanTask::publish_ordered()
{
    auto& output = *results_.front();
    if (auto page = ordered_projection_->next(output.limit)) {
        output.pending.push_back({std::move(page->bytes), page->rows});
        pending_ = true;
        return true;
    }
    return false;
}

void ScanTask::close_active_scan()
{
    accumulate_input_metrics(active_input_metrics());
    scan_.reset();
    scan_aggregation_.reset();
    active_local_weight_ = 0;
    active_local_splits_ = 0;
}

iceberg::ParquetInputMetrics ScanTask::active_input_metrics() const
{
    if (scan_) {
        return scan_->input_metrics();
    }
    if (scan_aggregation_) {
        return scan_aggregation_->input_metrics();
    }
    return {};
}

void ScanTask::accumulate_input_metrics(const iceberg::ParquetInputMetrics& metrics)
{
    physical_input_bytes_ += metrics.compressed_bytes;
    physical_input_rows_ += metrics.selected_rows;
    physical_input_read_time_ += std::chrono::nanoseconds(metrics.read_ns);
    processed_input_bytes_ += metrics.processed_bytes;
    processed_input_rows_ += metrics.processed_rows;
}

iceberg::ParquetInputMetrics ScanTask::physical_input_metrics() const
{
    auto metrics = active_input_metrics();
    metrics.compressed_bytes += physical_input_bytes_;
    metrics.selected_rows += physical_input_rows_;
    metrics.read_ns += static_cast<std::uint64_t>(physical_input_read_time_.count());
    metrics.processed_bytes = 0;
    metrics.processed_rows = 0;
    return metrics;
}

iceberg::ParquetInputMetrics ScanTask::processed_input_metrics() const
{
    const auto active = active_input_metrics();
    return {0, 0, 0, processed_input_bytes_ + active.processed_bytes, processed_input_rows_ + active.processed_rows};
}

void ScanTask::open_scan(iceberg::Split split, std::int64_t weight)
{
    // 先绑定分区值并校验所有数据/删除文件授权，再创建扫描器。
    // Join 场景使用独立 scan_connection_，避免扫描流和 Join 临时表互相中断。
    const auto partitions = plan::bind_partition_values(plan_, split);
    authorize_parquet(split.path, split.file_size, warehouse_, s3_prefix_);
    for (auto& file : split.position_deletes) {
        authorize_parquet(file.path, file.file_size, warehouse_, s3_prefix_);
    }
    auto connection = scan_connection_ ? scan_connection_->handle : connection_;
    if (scan_aggregation_plan_) {
        scan_aggregation_ = std::make_unique<ScanAggregationPipeline>(
            connection, split, plan_, partitions, *scan_aggregation_plan_);
        active_local_weight_ = weight;
        active_local_splits_ = 1;
        return;
    }
    const ScopedElapsed elapsed{timing_.parquet};
    // 仅在广播已封口后为后续 split 添加必要条件，不等待、不重放。原 Join 仍处理重复键和剩余谓词。
    const bool probe = join_pipeline_ && join_pipeline_plan_->probe_key;
    if (probe) {
        if (!timing_.first_probe) timing_.first_probe = Clock::now();
        // 多路广播只有在所有输入封口且临时表提交后才创建 JoinPipeline。
        const auto keys = join_pipeline_plan_->materializes(1)
            ? materialized_keys_.values() : join_pipeline_->source(1).completed_broadcast_keys();
        if (keys && !parquet_filter_) {
            std::string predicate = " WHERE FALSE";
            if (!keys->empty()) {
                predicate = " WHERE " + engine::column_name(*join_pipeline_plan_->probe_key) + " IN (";
                for (std::size_t i = 0; i < keys->size(); ++i) {
                    if (i) predicate += ", ";
                    predicate += std::to_string((*keys)[i]);
                }
                predicate += ')';
            }
            parquet_filter_ = iceberg::ParquetQuery{"SELECT *", std::move(predicate)};
        } else if (!keys && !join_pipeline_plan_->materializes(1)) {
            probe_mask_ = join_pipeline_->source(1).completed_broadcast_mask();
        }
    }
    // 只合并已到达的输入，不为凑批等待，也不跨越 LIMIT、位置删除或分区值。
    protocol::IcebergSplit* peer = nullptr;
    // 大广播超过键集预算后仍可并行读取；流式广播尚未封口时保留下一次打开文件的过滤机会。
    const bool unordered = parquet_filter_ || probe_mask_ || (probe && join_pipeline_plan_->materializes(1));
    if (database_ && unordered && !remaining_rows_ && iceberg::can_pair_scan(split) && !local_splits_.empty() &&
        iceberg::can_pair_scan(local_splits_.front().file)) {
        peer = &local_splits_.front();
        plan::bind_partition_values(plan_, peer->file);
        authorize_parquet(peer->file.path, peer->file.file_size, warehouse_, s3_prefix_);
        if (!scan_connection_) scan_connection_ = std::make_unique<ScanConnection>(database_, query_memory_limit_);
        scan_connection_->allow_unordered_scan();
        connection = scan_connection_->handle;
    }
    scan_ = std::make_unique<iceberg::ParquetScan>(connection, split, plan_.columns, plan_.predicate, partitions,
                                                  plan_.like, parquet_filter_ ? &*parquet_filter_ : nullptr,
                                                  peer ? &peer->file : nullptr);
    active_local_weight_ = peer ? protocol::accumulate_split_weight(weight, peer->weight) : weight;
    active_local_splits_ = peer ? 2 : 1;
    if (peer) {
        local_splits_.pop_front();
        ++timing_.paired_scans;
    }
    if (probe) {
        timing_.probe_splits += active_local_splits_;
        if (parquet_filter_ || probe_mask_) timing_.filtered_probe_splits += active_local_splits_;
    }
}

std::optional<iceberg::ProjectedRows> ScanTask::read_scan_columns(std::size_t limit)
{
    const ScopedElapsed elapsed{timing_.parquet};
    return scan_->next_columns(limit);
}

std::optional<protocol::BigintPage> ScanTask::read_scan_bigints()
{
    const ScopedElapsed elapsed{timing_.parquet};
    return scan_->next();
}

ScanState ScanTask::consume_join_output(const iceberg::ProjectedRows& rows)
{
    // Join 输出可进入中间/分组聚合，也可直接投影发布。未被聚合消费时必须立即编码，
    // 因为 rows 中的 VARCHAR 视图只在当前 DuckDB chunk 周期内有效。
    if (intermediate_aggregation_) {
        intermediate_aggregation_->add(rows);
    } else if (finalize_local_aggregation_) {
        finalize_local_aggregation_->add(rows);
    } else if (grouped_aggregation_) {
        grouped_aggregation_->add(rows);
    } else {
        if (plan_.output_projection.empty()) publish_projection(rows);
        else publish_projection(project_rows(rows, plan_.output_projection));
        return flush_pages() ? ScanState::running : ScanState::blocked_on_output;
    }
    return ScanState::running;
}

ScanState ScanTask::step_join_pipeline()
{
    // 惰性创建 JoinPipeline。广播物化路径先完成广播 split 和临时表封口，再创建多路
    // RemoteSource；普通路径按 channel 推进本地扫描或远端等待。
    // DuckDB 返回 output 后立即消费，waiting 则回到调度器等待对应 source。
    if (!join_pipeline_) {
        const auto& plan = *join_pipeline_plan_;
        if (plan.materialize_broadcasts) {
            if (!broadcast_connection_) {
                broadcast_connection_ = std::make_unique<ScanConnection>(database_, query_memory_limit_);
                broadcast_inputs_.resize(plan.sources.size());
                scalar_broadcast_seen_.resize(plan.sources.size());
                for (std::size_t channel = 0; channel < plan.sources.size(); ++channel) {
                    if (plan.materializes(channel)) {
                        broadcast_inputs_[channel] = std::make_unique<engine::TemporaryTable>(
                            broadcast_connection_->handle, JoinPipelinePlan::broadcast_table_name(channel),
                            plan.sources[channel].layout);
                    }
                }
            }
            if (next_remote() != remotes_.end()) return ScanState::ready_for_remote;
            for (std::size_t channel = 0; channel < broadcast_inputs_.size(); ++channel) {
                if (broadcast_inputs_[channel] && !splits_.source_sealed(plan.sources[channel].node)) {
                    return ScanState::waiting_for_input;
                }
            }
            for (auto& table : broadcast_inputs_) {
                if (table) table->finish();
            }
            broadcast_inputs_.clear();
        }
        join_pipeline_ = std::make_unique<JoinPipeline>(
            broadcast_connection_ ? broadcast_connection_->handle : connection_, plan);
    }
    bool waiting_for_split = false;
    // 小广播和本地扫描同时请求输入时，优先交付已就绪的广播，尽早封口。
    const auto channels = join_pipeline_plan_->sources.size();
    bool yield_probe = false;
    for (std::size_t index = 0; index < channels; ++index) {
        const auto channel = join_pipeline_plan_->probe_key && channels == 2 ? 1 - index : index;
        if (join_pipeline_plan_->materializes(channel)) continue;
        auto& stream = join_pipeline_->source(channel);
        if (!stream.waiting()) continue;
        const auto& source = join_pipeline_plan_->sources[channel];
        if (!source.fragment.empty()) {
            if (std::any_of(remotes_.begin(), remotes_.end(), [&](const auto& remote) { return join_channel(remote) == channel; })) {
                return ScanState::ready_for_remote;
            }
            if (prefetch_channel_ == channel) {
                waiting_for_split = true;
                continue;
            }
        } else {
            if (!scan_ && !local_splits_.empty()) {
                // 广播启动或刚交付一页时，读取者可能还没挂回等待点。先让 DuckDB 执行一次，
                // 没有新取页进展时最多让出一个调度周期，避免相互依赖的 Pipeline 一直等待。
                if (channel == 0 && channels == 2 && join_pipeline_plan_->probe_key &&
                    !join_pipeline_plan_->materializes(1) && probe_yield_at_fetch_ != timing_.fetch_attempts &&
                    join_pipeline_->source(1).collecting_broadcast_keys()) {
                    yield_probe = true;
                    continue;
                }
                auto split = std::move(local_splits_.front());
                local_splits_.pop_front();
                open_scan(std::move(split.file), split.weight);
            }
            if (scan_) {
                if (auto rows = read_scan_columns(protocol::result_buffer_bytes)) {
                    if (!parquet_filter_ && (!plan_.scan_output.empty() || plan_.scan_filter || !plan_.scan_constraints.empty())) {
                        rows = filter_scan(*rows);
                    }
                    if (probe_mask_) probe_mask_->filter(*rows, *join_pipeline_plan_->probe_key);
                    if (rows->count != 0) stream.push(std::move(*rows));
                } else {
                    close_active_scan();
                }
                return ScanState::running;
            }
        }
        if (splits_.source_sealed(source.node)) stream.finish();
        else waiting_for_split = true;
    }
    using Status = engine::QueryPipeline::Status;
    Status status;
    {
        const ScopedElapsed elapsed{timing_.join_step};
        status = join_pipeline_->step();
    }
    if (yield_probe) {
        probe_yield_at_fetch_ = timing_.fetch_attempts;
        if (status == Status::waiting && !join_pipeline_->source(1).waiting()) {
            return ScanState::waiting_for_scan;
        }
    }
    switch (status) {
        case Status::running: return ScanState::running;
        case Status::waiting: {
            // 缺 split 或预取未返回时，已有 waiter 无法推进，不能反复用它唤醒自己。
            if (waiting_for_split) return ScanState::waiting_for_scan;
            return join_pipeline_->waiting() ? ScanState::running : ScanState::waiting_for_source;
        }
        case Status::output: return consume_join_output(join_pipeline_->output());
        case Status::finished:
            timing_.remote_page_work += join_pipeline_->input_work();
            join_pipeline_.reset();
            broadcast_connection_.reset();
            pipeline_joins_ = plan_.joins.size();
            return ScanState::running;
    }
    throw std::logic_error("Unknown DuckDB Join state");
}

// 每路输入都可能由 DuckDB 后台线程先请求。物化广播表没有对应的流式输入。
void ScanTask::wake_on_input(const std::function<void()>& wake)
{
    if (state_ != ScanState::waiting_for_source) return;
    if (remote_pipeline_) {
        remote_pipeline_->input().wake_on_input(wake);
        return;
    }
    for (std::size_t channel = 0; channel < join_pipeline_plan_->sources.size(); ++channel) {
        if (!join_pipeline_plan_->materializes(channel)) join_pipeline_->source(channel).wake_on_input(wake);
    }
}

ScanState ScanTask::step()
{
    if (state_ == ScanState::draining || terminal(state_)) {
        return state_;
    }
    // 正常路径按 pending output、远端响应、prefetch、split、扫描和算子状态推进。
    // catch 中的资源超限、数值异常和通用异常都会先 release()，再标记 failed 并重新抛出；
    // Scheduler 捕获后发布终态 readback，避免 Coordinator 的状态轮询一直等待。
    try {
        if (pending_) {
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if (remaining_rows_ && *remaining_rows_ == 0) {
            // 输出页仍由下游确认。Coordinator 在本 Stage 开始排空后取消未读完的上游。
            close_active_scan();
            remotes_.clear();
            splits_.cancel();
            return finish_output();
        }
        if (remote_response_) {
            return state_ = consume_remote();
        }
        if (prefetched_response_ &&
            (!join_pipeline_ || join_pipeline_->source(join_channel(prefetched_response_->input)).waiting())) {
            remote_response_ = std::exchange(prefetched_response_, std::nullopt);
            return state_ = consume_remote();
        }
        if (!plan_.joins.empty() || !plan_.remote_fragment.empty() || plan_.remote_projection ||
            !plan_.grouped_remote_inputs.empty()) {
            while (auto next = splits_.try_pop()) {
                if (auto* local = std::get_if<protocol::IcebergSplit>(&next->split)) {
                    local_splits_.push_back(std::move(*local));
                    continue;
                }
                auto remote = std::get<protocol::RemoteSplit>(std::move(next->split));
                if (plan_.remote_projection && ordered_projection_) {
                    ordered_projection_->add_source(remote.producer);
                }
                RemoteInput input{std::move(remote)};
                input.timing_index = register_exchange_input(input.split);
                if (!plan_.joins.empty()) {
                    const auto binding = join_split_input(plan_, next->plan_node);
                    input.join_index = binding.index;
                    input.left = binding.left;
                } else if (!plan_.grouped_remote_inputs.empty()) {
                    input.grouped_input = grouped_remote_input(plan_, next->plan_node);
                }
                remotes_.push_back(std::move(input));
            }
            if (plan_.remote_projection && plan_.remote_projection->mode == RemoteMode::merge &&
                ordered_projection_ &&
                splits_.input_complete() && publish_ordered()) {
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            if (join_pipeline_plan_ && pipeline_joins_ == 0) {
                return state_ = step_join_pipeline();
            }
            if ((final_aggregation_plan_ || plan_.window) && !remote_pipeline_finished_) {
                if (!remote_pipeline_) {
                    remote_pipeline_ = plan_.window ? std::make_unique<engine::RemoteQueryPipeline>(
                        connection_, plan_.window->sql, plan_.window->input_layout, plan_.window->layout)
                        : std::make_unique<engine::RemoteQueryPipeline>(
                            connection_, final_aggregation_plan_->sql, plan_.grouped_aggregation->input_layout,
                            final_aggregation_plan_->intermediate, true);
                }
                if (remote_pipeline_->input().waiting()) {
                    if (!remotes_.empty()) return state_ = ScanState::ready_for_remote;
                    if (!splits_.input_complete()) return state_ = ScanState::waiting_for_input;
                    remote_pipeline_->input().finish();
                }
                using Status = engine::QueryPipeline::Status;
                switch (remote_pipeline_->step()) {
                    case Status::running: return state_ = ScanState::running;
                    case Status::waiting:
                        // 优先处理等待输入的 source，其他 DuckDB 步骤沿用有界延迟。
                        return state_ = remote_pipeline_->input().waiting()
                            ? ScanState::running : ScanState::waiting_for_source;
                    case Status::output: {
                        auto rows = remote_pipeline_->output();
                        if (plan_.window && plan_.window->filter) {
                            rows = filter_rows(rows, plan_.window->filter);
                        }
                        publish_projection(project_rows(rows,
                            plan_.window ? plan_.window->output : final_aggregation_plan_->output));
                        return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
                    }
                    case Status::finished:
                        timing_.remote_page_work += remote_pipeline_->input().work();
                        remote_pipeline_.reset();
                        remote_pipeline_finished_ = true;
                        return state_ = ScanState::running;
                }
            }
            if (!remotes_.empty()) {
                return state_ = next_remote() == remotes_.end() ? ScanState::waiting_for_input : ScanState::ready_for_remote;
            }
            if (prefetch_channel_) return state_ = ScanState::waiting_for_scan;
            if (!scan_ && !local_splits_.empty()) {
                auto split = std::move(local_splits_.front());
                local_splits_.pop_front();
                open_scan(std::move(split.file), split.weight);
            }
        } else if (!scan_ && !scan_aggregation_) {
            const std::size_t capacity = parquet_filter_ && !remaining_rows_ ? 2 : 1;
            while (local_splits_.size() < capacity) {
                auto next = splits_.try_pop();
                if (!next) break;
                local_splits_.push_back(std::get<protocol::IcebergSplit>(std::move(next->split)));
            }
            if (!local_splits_.empty()) {
                auto split = std::move(local_splits_.front());
                local_splits_.pop_front();
                open_scan(std::move(split.file), split.weight);
            }
        }
        if (scan_aggregation_) {
            using Status = ScanAggregationPipeline::Status;
            switch (scan_aggregation_->step()) {
                case Status::running: return state_ = ScanState::running;
                case Status::waiting: return state_ = ScanState::waiting_for_scan;
                case Status::output:
                    publish_projection(scan_aggregation_->output());
                    return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
                case Status::finished:
                    if (scan_aggregation_->submitted()) ++scan_aggregation_splits_;
                    close_active_scan();
                    return state_ = ScanState::running;
            }
        }
        if (scan_) {
            if (!plan_.joins.empty()) {
                if (const auto rows = read_scan_columns(results_.front()->limit)) {
                    // 短路后读完未交给 Join 的 split，保留扫描错误语义。
                    if (join_pipeline_plan_) return state_ = ScanState::running;
                    if (upstream_aggregation_) {
                        upstream_aggregation_->add(*rows);
                    } else if (plan_.scan_filter || !plan_.scan_constraints.empty() || !plan_.scan_output.empty()) {
                        join_at(0).append(true, filter_scan(*rows).columns);
                    } else {
                        join_at(0).append(true, rows->columns);
                    }
                } else {
                    close_active_scan();
                }
                return state_ = ScanState::running;
            }
            if (grouped_aggregation_) {
                if (const auto rows = read_scan_columns(results_.front()->limit)) {
                    grouped_aggregation_->add(*rows);
                } else {
                    close_active_scan();
                }
                return state_ = ScanState::running;
            }
            if (plan_.decimal_partial) {
                if (const auto rows = read_scan_columns(results_.front()->limit)) {
                    decimal_sum_.add(*plan_.decimal_partial, *rows);
                } else {
                    close_active_scan();
                }
                return state_ = ScanState::running;
            }
            if (!plan_.scan_projection.empty()) {
                if (const auto rows = read_scan_columns(results_.front()->limit)) {
                    if (plan_.scan_filter || !plan_.scan_constraints.empty()) {
                        publish_projection(project_rows(filter_scan(*rows), plan_.scan_projection));
                    } else {
                        publish_projection(project_rows(*rows, plan_.scan_projection));
                    }
                } else {
                    close_active_scan();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            if (!plan_.scan_output.empty()) {
                if (const auto rows = read_scan_columns(results_.front()->limit)) {
                    auto filtered = filter_scan(*rows);
                    if (plan_.typed_projection) {
                        publish_projection(filtered);
                    } else {
                        protocol::BigintPage page;
                        for (auto& column : filtered.columns) {
                            page.push_back(std::get<protocol::BigintColumn>(std::move(column)));
                        }
                        consume_bigint_scan(page);
                    }
                } else {
                    close_active_scan();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            if (plan_.typed_projection) {
                if (const auto rows = read_scan_columns(results_.front()->limit)) {
                    publish_projection(*rows);
                } else {
                    close_active_scan();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            const auto rows = read_scan_bigints();
            if (!rows) {
                close_active_scan();
            } else {
                consume_bigint_scan(*rows);
            }
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if (!splits_.input_complete()) {
            return state_ = ScanState::waiting_for_input;
        }
        if (upstream_aggregation_ && !joins_.empty()) {
            if (const auto rows = upstream_aggregation_->next(results_.front()->limit)) {
                if (plan_.join_input_projection.empty()) {
                    join_at(0).append(!plan_.aggregate_join_right, rows->columns);
                } else {
                    const auto projected = project_rows(*rows, plan_.join_input_projection);
                    join_at(0).append(!plan_.aggregate_join_right, projected.columns);
                }
                return state_ = ScanState::running;
            }
            upstream_aggregation_.reset();
        }
        while (next_join_ < joins_.size()) {
            if (const auto rows = join_at(next_join_).next()) {
                if (next_join_ + 1 < joins_.size()) {
                    join_at(next_join_ + 1).append(!plan_.joins[next_join_ + 1].previous_output_on_right, rows->columns);
                    return state_ = ScanState::running;
                }
                return state_ = consume_join_output(*rows);
            }
            joins_[next_join_++].reset();
        }
        if (upstream_aggregation_) {
            if (const auto rows = upstream_aggregation_->next(results_.front()->limit)) {
                grouped_aggregation_->add(*rows);
                return state_ = ScanState::running;
            }
            upstream_aggregation_.reset();
        }
        if (intermediate_aggregation_) {
            if (const auto rows = intermediate_aggregation_->next(results_.front()->limit)) {
                finalize_local_aggregation_->add(*rows);
                return state_ = ScanState::running;
            }
            intermediate_aggregation_.reset();
        }
        if (finalize_local_aggregation_) {
            if (const auto rows = finalize_local_aggregation_->next(results_.front()->limit)) {
                grouped_aggregation_->add(*rows);
                return state_ = ScanState::running;
            }
            finalize_local_aggregation_.reset();
        }
        while (next_grouped_input_ < grouped_remote_aggregations_.size()) {
            auto& branch = grouped_remote_aggregations_[next_grouped_input_];
            if (branch) {
                const auto limit = results_.front()->limit;
                if (const auto rows = branch->final.next(limit)) {
                    branch->partial.add(*rows);
                    return state_ = ScanState::running;
                }
                if (const auto rows = branch->partial.next(limit)) {
                    grouped_aggregation_->add(*rows);
                    return state_ = ScanState::running;
                }
                branch.reset();
            }
            ++next_grouped_input_;
        }
        if (grouped_aggregation_) {
            if (const auto rows = grouped_aggregation_->next(results_.front()->limit)) {
                if (plan_.top_n_after_aggregation) {
                    ordered_projection_->append({}, protocol::encode_projection(rows->columns, rows->count));
                    return state_ = ScanState::running;
                }
                publish_projection(*rows);
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            grouped_aggregation_.reset();
        }
        if (ordered_projection_) {
            if (publish_ordered()) {
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            ordered_projection_.reset();
        }
        if (!groups_.empty()) {
            publish_groups();
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if ((plan_.operation == Operation::partial_sum || plan_.operation == Operation::final_sum) && !sum_published_) {
            publish_rows({{sum_}});
            sum_published_ = true;
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if ((plan_.operation == Operation::partial_decimal_sum || plan_.operation == Operation::final_decimal_sum) &&
            !sum_published_) {
            auto& output = *results_.front();
            output.pending.push_back({decimal_sum_.finish(plan_.operation == Operation::partial_decimal_sum), 1});
            pending_ = true;
            sum_published_ = true;
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        distinct_.clear();
        return finish_output();
    } catch (const ResourceLimitExceeded& failure) {
        resource_failure_kind_ = failure.kind();
        std::string message = failure.what();
        if (database_ && (failure.kind() == ResourceLimitExceeded::Kind::duckdb_memory ||
                          failure.kind() == ResourceLimitExceeded::Kind::duckdb_spill)) {
            const auto& database = *reinterpret_cast<duckdb::DatabaseWrapper*>(database_)->database->instance;
            const auto& pool = duckdb::BufferManager::GetBufferManager(database);
            message += " (worker pool=" + std::to_string(pool.GetUsedMemory()) + "/" +
                std::to_string(pool.GetMaxMemory()) + " bytes, spill=" + std::to_string(pool.GetUsedSwap());
            if (const auto limit = pool.GetMaxSwap(); limit.IsValid()) {
                message += "/" + std::to_string(limit.GetIndex());
            }
            message += " bytes, retained pages=" + std::to_string(retained_page_bytes()) + " bytes)";
        }
        fail_resource(std::move(message));
        throw;
    } catch (const std::overflow_error&) {
        numeric_overflow_ = true;
        release();
        state_ = ScanState::failed;
        throw;
    } catch (const std::domain_error&) {
        division_by_zero_ = true;
        release();
        state_ = ScanState::failed;
        throw;
    } catch (...) {
        release();
        state_ = ScanState::failed;
        throw;
    }
}

exchange::ReadResult ScanTask::results(std::uint64_t token, std::size_t max_bytes)
{
    return results(0, token, max_bytes);
}

ScanState ScanTask::finish_output()
{
    // finish 只封闭生产，不删除已发布页。广播路径还要等待所有消费者关闭，
    // 才能由 settle_broadcast() 决定 finished 或 canceled。
    state_ = ScanState::draining;
    if (broadcast_) {
        broadcast_->finish();
        settle_broadcast();
    } else if (!plan_.round_robin || arbitrary_pages_.empty()) {
        for (auto& output : results_) {
            output->buffer.finish();
        }
    }
    return state_;
}

void ScanTask::acknowledge(std::uint64_t token)
{
    acknowledge(0, token);
}

void ScanTask::finish_results()
{
    finish_results(0);
}

exchange::ReadResult ScanTask::results(std::uint32_t partition, std::uint64_t token, std::size_t max_bytes)
{
    // ARBITRARY 路径把 accumulated arbitrary_pages 按需移入默认 ResultBuffer，
    // 再复用统一 token/ACK 合同。闭包后的终态读取保留兼容的 EOS 语义。
    if (broadcast_) {
        return broadcast_->read(partition, token, max_bytes);
    }
    if (!closed_tokens_.empty()) {
        const auto first = closed_tokens_.at(partition);
        // 终态仍沿用已销毁缓冲区的 token 和重复读取合同。
        return token < first ? exchange::ReadResult{token, token, false, {}}
                             : exchange::ReadResult{token, token, true, {}};
    }
    auto& output = *results_.at(partition);
    auto result = output.buffer.read(token, max_bytes);
    if (!plan_.round_robin || output.closed || !result.pages.empty() || token != output.buffer.first_token()) {
        return result;
    }
    std::size_t assigned = 0;
    while (!arbitrary_pages_.empty()) {
        auto& page = arbitrary_pages_.front();
        if (assigned != 0 && page.bytes.size() > max_bytes - assigned) {
            break;
        }
        if (!output.buffer.try_push(page.bytes)) {
            break;
        }
        arbitrary_bytes_ -= page.bytes.size();
        assigned += page.bytes.size();
        arbitrary_pages_.pop_front();
        if (assigned >= max_bytes) {
            break;
        }
    }
    if (state_ == ScanState::draining && arbitrary_pages_.empty()) {
        for (auto& consumer : results_) {
            consumer->buffer.finish();
        }
    }
    return output.buffer.read(token, max_bytes);
}

void ScanTask::acknowledge(std::uint32_t partition, std::uint64_t token)
{
    if (broadcast_) {
        broadcast_->acknowledge(partition, token);
        return;
    }
    if (!closed_tokens_.empty()) {
        closed_tokens_.at(partition);
        return;
    }
    results_.at(partition)->buffer.acknowledge(token);
}

void ScanTask::finish_results(std::uint32_t partition)
{
    if (terminal(state_)) {
        return;
    }
    if (broadcast_) {
        broadcast_->close(partition);
        settle_broadcast();
        return;
    }
    auto& output = *results_.at(partition);
    output.closed = true;
    output.pending.clear();
    output.buffer.destroy();
    if (std::all_of(results_.begin(), results_.end(), [](const auto& entry) { return entry->closed; })) {
        const bool drained = state_ == ScanState::draining;
        release();
        state_ = drained ? ScanState::finished : ScanState::canceled;
    }
}

std::size_t ScanTask::buffered_bytes() const
{
    if (broadcast_) {
        return broadcast_->buffered_bytes();
    }
    std::size_t bytes = arbitrary_bytes_;
    for (const auto& output : results_) {
        bytes += output->buffer.buffered_bytes();
    }
    return bytes;
}

std::size_t ScanTask::retained_page_bytes() const
{
    auto bytes = buffered_bytes();
    for (const auto& output : results_) {
        for (const auto& page : output->pending) bytes += page.bytes.size();
    }
    if (remote_response_ && remote_response_->fetch.page) {
        bytes += remote_response_->fetch.page->body.size();
    }
    if (prefetched_response_ && prefetched_response_->fetch.page) {
        bytes += prefetched_response_->fetch.page->body.size();
    }
    if (remote_pipeline_) bytes += remote_pipeline_->input().retained_page_bytes();
    if (join_pipeline_) bytes += join_pipeline_->retained_page_bytes();
    return bytes;
}

// 释放执行资源和结果缓冲。先中止 BroadcastBuffer、复位扫描/Pipeline/连接和远端响应，
// 再汇总 timing/ACK 并记录各缓冲的 first_token，最后清空 results_。
// 调用方必须持有 Task mutex，且该过程发生在 TaskEntry::Connection 关闭之前。
void ScanTask::release()
{
    if (broadcast_) {
        broadcast_->abort();
    }
    close_active_scan();
    if (remote_pipeline_) timing_.remote_page_work += remote_pipeline_->input().work();
    if (join_pipeline_) timing_.remote_page_work += join_pipeline_->input_work();
    remote_pipeline_.reset();
    join_pipeline_.reset();
    broadcast_inputs_.clear();
    broadcast_connection_.reset();
    scan_connection_.reset();
    joins_.clear();
    ordered_projection_.reset();
    grouped_aggregation_.reset();
    grouped_remote_aggregations_.clear();
    upstream_aggregation_.reset();
    intermediate_aggregation_.reset();
    finalize_local_aggregation_.reset();
    arbitrary_pages_.clear();
    arbitrary_bytes_ = 0;
    remotes_.clear();
    remote_response_.reset();
    prefetched_response_.reset();
    local_splits_.clear();
    std::unordered_set<std::optional<std::int64_t>>().swap(distinct_);
    decltype(groups_)().swap(groups_);
    splits_.cancel();
    for (std::size_t partition = 0; partition < results_.size(); ++partition) {
        const auto& buffer = results_[partition]->buffer;
        if (!timing_.partition_acknowledgements.empty()) {
            timing_.partition_acknowledgements[partition] = buffer.acknowledgements();
        }
        closed_tokens_.push_back(buffer.first_token());
    }
    results_.clear();
}

void ScanTask::cancel(bool abort)
{
    if (!terminal(state_)) {
        release();
        state_ = abort ? ScanState::aborted : ScanState::canceled;
    }
}

void ScanTask::fail_resource(std::string message)
{
    resource_failure_ = std::move(message);
    release();
    state_ = ScanState::failed;
}

void ScanTask::fail_plan_rejection(std::string message)
{
    plan_rejection_ = std::move(message);
    release();
    state_ = ScanState::failed;
}

void ScanTask::fail_generic(std::string message)
{
    failure_message_ = std::move(message);
    release();
    state_ = ScanState::failed;
}

void ScanTask::fail_upstream_task(std::string message)
{
    upstream_failure_ = std::move(message);
    release();
    state_ = ScanState::failed;
}

void ScanTask::fail_abandoned(std::string message)
{
    failure_message_ = std::move(message);
    abandoned_ = true;
    release();
    state_ = ScanState::failed;
}

}
