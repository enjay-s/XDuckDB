#include "task/scan_task.hpp"
#include "engine/expression_evaluator.hpp"

#include "duckdb.h"
#include "exchange/bigint_partition.hpp"
#include "protocol/result_http.hpp"
#include "task/resource_limit.hpp"

#include <algorithm>
#include <charconv>
#include <exception>
#include <stdexcept>
#include <type_traits>

namespace xduckdb::task {
namespace {

using Operation = plan::BigintScanPlan::Operation;
using RemoteMode = plan::RemoteProjectionPlan::Mode;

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
    return (number(first + 1, stage_end, 1024) << 54) |
           (number(stage_end + 1, partition_end, 16384) << 40);
}

plan::BigintScanPlan read_plan(std::string_view first_update, std::string_view catalog_id, bool static_s3)
{
    const auto update = protocol::decode_iceberg_task_update(first_update, catalog_id, static_s3);
    if (!update.fragment) {
        throw std::invalid_argument("The first Trino task update must carry a Fragment");
    }
    return plan::decode_bigint_scan_plan(*update.fragment, catalog_id);
}

std::vector<std::string_view> input_nodes(const plan::BigintScanPlan& plan)
{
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

JoinSplitInput join_split_input(const plan::BigintScanPlan& plan, std::string_view name)
{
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
    explicit ScanConnection(duckdb_database database)
    {
        if (!database || duckdb_connect(database, &handle) != DuckDBSuccess) {
            throw std::runtime_error("Could not open a DuckDB operator connection");
        }
    }
    ~ScanConnection() { duckdb_disconnect(&handle); }
    duckdb_connection handle = nullptr;
};

struct ScanTask::JoinExecution {
    JoinExecution(duckdb_connection primary, duckdb_database database, const plan::BigintJoinPlan& plan, bool first)
        : connection(first ? nullptr : std::make_unique<ScanConnection>(database)),
          join(connection ? connection->handle : primary, plan) {}

    std::unique_ptr<ScanConnection> connection;
    BigintJoin join;
};

ScanTask::ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
                   std::string_view first_update, std::size_t buffer_bytes, std::string task_id, FetchRemote fetch,
                   std::string s3_prefix, duckdb_database database, bool scan_aggregation, bool final_aggregation,
                   bool join_pipeline)
    : connection_(connection), database_(database), catalog_id_(std::move(catalog_id)),
      warehouse_(std::filesystem::canonical(warehouse)), plan_(read_plan(first_update, catalog_id_, !s3_prefix.empty())),
      splits_(split_sources(plan_)),
      task_id_(std::move(task_id)), fetch_(std::move(fetch)), s3_prefix_(std::move(s3_prefix)), output_budget_(buffer_bytes)
{
    if (!connection_ || !std::filesystem::is_directory(warehouse_)) {
        throw std::invalid_argument("Expected a DuckDB connection and a fixture warehouse directory");
    }
    if ((!plan_.joins.empty() || !plan_.remote_fragment.empty() || plan_.remote_projection) &&
        (!fetch_ || std::count(task_id_.begin(), task_id_.end(), '.') != 3)) {
        throw std::invalid_argument("RemoteSource requires a Trino node and task ID");
    }
    if (plan_.remote_projection && plan_.remote_projection->mode != RemoteMode::pass) {
        ordered_projection_ = std::make_unique<OrderedProjection>(*plan_.remote_projection, database_);
    } else if (plan_.top_n_after_aggregation) {
        ordered_projection_ = std::make_unique<OrderedProjection>(*plan_.top_n_after_aggregation);
    }
    if (scan_aggregation) {
        scan_aggregation_plan_ = ScanAggregationPlan::bind(plan_);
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
    }
    if (plan_.grouped_aggregation && !scan_aggregation_plan_ && !final_aggregation_plan_ &&
        (!join_pipeline_plan_ || !join_pipeline_plan_->partial_aggregation)) {
        grouped_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.grouped_aggregation, database_);
        if (!plan_.constant_rows.empty()) {
            grouped_aggregation_->add_constants(plan_.constant_rows);
            plan_.constant_rows.clear();
        }
    }
    if (plan_.upstream_aggregation && (!join_pipeline_plan_ || !join_pipeline_plan_->aggregate_input)) {
        upstream_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.upstream_aggregation, database_);
    }
    if (plan_.intermediate_aggregation && (!join_pipeline_plan_ || !join_pipeline_plan_->partial_aggregation)) {
        intermediate_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.intermediate_aggregation, database_);
        if (!plan_.finalize_local_aggregation || !grouped_aggregation_) {
            throw std::invalid_argument("Incomplete local aggregation pipeline");
        }
        finalize_local_aggregation_ = std::make_unique<GroupedAggregation>(*plan_.finalize_local_aggregation, database_);
    }
    if (plan_.broadcast) {
        broadcast_.emplace(buffer_bytes);
    }
    if (!plan_.joins.empty() && !plan_.columns.empty()) {
        // Parquet 流与 Join 临时表分别使用独立连接，append 不会中断扫描结果。
        scan_connection_ = std::make_unique<ScanConnection>(database);
    }
    if (!join_pipeline_plan_) joins_.resize(plan_.joins.size());
    const auto partitions = plan_.buckets.empty() ? 1 : *std::max_element(plan_.buckets.begin(), plan_.buckets.end()) + 1;
    closed_tokens_.reserve(partitions);
    for (std::uint32_t partition = 0; partition < partitions; ++partition) {
        results_.push_back(std::make_unique<Output>(plan_.round_robin ? buffer_bytes : buffer_bytes / partitions));
    }
    update(first_update);
}

ScanTask::~ScanTask() = default;

std::vector<std::string_view> ScanTask::sources() const
{
    return input_nodes(plan_);
}

BigintJoin& ScanTask::join_at(std::size_t index)
{
    auto& execution = joins_.at(index);
    if (!execution) {
        execution = std::make_unique<JoinExecution>(connection_, database_, plan_.joins[index], index == 0);
    }
    return execution->join;
}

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
        if (!plan_.joins.empty()) {
            fragment = join_split_input(plan_, assignment.plan_node).binding.fragment;
        }
        const auto producer_prefix = query + "." + std::string(fragment) + ".";
        for (const auto& split : assignment.splits) {
            const auto remote = std::get_if<protocol::RemoteSplit>(&split);
            const bool remote_assigned = !fragment.empty() || plan_.remote_projection.has_value();
            if ((remote != nullptr) != remote_assigned) {
                throw std::invalid_argument("Task split does not match its plan source");
            }
            if (remote) {
                const auto producer = std::string_view(remote->producer);
                const auto stage_start = producer.find('.') + 1;
                const auto stage_end_in_producer = producer.find('.', stage_start);
                const auto producer_stage = producer.substr(stage_start, stage_end_in_producer - stage_start);
                const bool matched = plan_.remote_projection
                    ? producer.substr(0, stage_start) == query + "." &&
                        stage_end_in_producer != std::string_view::npos &&
                        std::find(plan_.remote_projection->fragments.begin(), plan_.remote_projection->fragments.end(),
                                  producer_stage) != plan_.remote_projection->fragments.end()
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
    if (join_pipeline_) {
        return std::find_if(remotes_.begin(), remotes_.end(), [&](const auto& source) {
            return join_pipeline_->source(join_channel(source)).waiting();
        });
    }
    if (broadcast_connection_) {
        return std::find_if(remotes_.begin(), remotes_.end(), [&](const auto& source) {
            return join_pipeline_plan_->materializes(join_channel(source));
        });
    }
    if (plan_.remote_projection && ordered_projection_) {
        return std::find_if(remotes_.begin(), remotes_.end(), [&](const auto& source) {
            return ordered_projection_->needs_input(source.split.producer);
        });
    }
    return remotes_.begin();
}

std::size_t ScanTask::join_channel(const RemoteInput& input)
{
    return input.join_index == 0 ? (input.left ? 0 : 1) : input.join_index + 1;
}

void ScanTask::fetch_remote_page(std::unique_lock<std::mutex>& state_lock)
{
    const auto next = next_remote();
    RemoteResponse result{};
    result.input = std::move(*next);
    remotes_.erase(next);
    state_lock.unlock();
    try {
        result.fetch = fetch_(result.input.split, result.input.token, result.input.instance);
    } catch (...) {
        result.failure = std::current_exception();
    }
    state_lock.lock();
    if (state_ == ScanState::ready_for_remote) {
        remote_response_.emplace(std::move(result));
        state_ = ScanState::running;
    }
}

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
            input.instance = response->instance;
            input.transport_failure_since.reset();
        } else {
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
        remotes_.push_back(std::move(input));
        return ScanState::waiting_for_remote;
    }
    if (auto* stream = final_aggregation_ ? &final_aggregation_->input()
                     : join_pipeline_ ? &join_pipeline_->source(join_channel(input)) : nullptr) {
        if (!response->body.empty()) {
            remote_bytes_ += response->body.size();
            stream->push(std::move(response->body), response->next_token - input.token);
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
            grouped_aggregation_->merge(bytes);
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
    remote_bytes_ += response->body.size();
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

iceberg::ProjectedRows ScanTask::filter_scan(const iceberg::ProjectedRows& rows) const
{
    std::vector<std::size_t> selected;
    selected.reserve(rows.count);
    for (std::size_t row = 0; row < rows.count; ++row) {
        if (engine::matches_scan(plan_.scan_filter, plan_.scan_constraints, rows.columns, row)) {
            selected.push_back(row);
        }
    }
    protocol::ProjectionPage output;
    const auto width = plan_.scan_output.empty() ? rows.columns.size() : plan_.scan_output.size();
    output.reserve(width);
    for (std::size_t index = 0; index < width; ++index) {
        const auto channel = plan_.scan_output.empty() ? index : plan_.scan_output[index];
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

iceberg::ProjectedRows ScanTask::project_rows(const iceberg::ProjectedRows& rows,
                                             const std::vector<plan::ProjectionBinding>& bindings)
{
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

bool ScanTask::flush_pages()
{
    if (broadcast_) {
        auto& queue = results_.front()->pending;
        while (!queue.empty()) {
            auto& page = queue.front();
            const auto size = page.bytes.size();
            if (!broadcast_->push(page.bytes)) {
                return false;
            }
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
    for (auto& output : results_) {
        while (!output->pending.empty()) {
            const auto& page = output->pending.front();
            if (!output->buffer.try_push(page.bytes)) {
                pending_ = true;
                break;
            }
            output_bytes_ += page.bytes.size();
            output_rows_ += page.rows;
            output->pending.pop_front();
        }
    }
    return !pending_;
}

void ScanTask::publish_projection(const iceberg::ProjectedRows& rows)
{
    std::vector<std::vector<std::size_t>> partitions(plan_.round_robin ? 1 : results_.size());
    for (std::size_t row = 0; row < rows.count; ++row) {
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
        auto columns = protocol::empty_projection(rows.columns);
        const auto overhead = 16 + 40 * columns.size();
        auto bytes = overhead;
        std::size_t count = 0;
        const auto publish = [&] {
            auto encoded = protocol::encode_projection(columns, count);
            if (plan_.round_robin) {
                arbitrary_bytes_ += encoded.size();
                output_bytes_ += encoded.size();
                output_rows_ += count;
                arbitrary_pages_.push_back({std::move(encoded), count});
            } else {
                output.pending.push_back({std::move(encoded), count});
            }
            pending_ = true;
        };
        for (const auto row : indices) {
            const auto size = protocol::projection_row_bytes(rows.columns, row);
            if (overhead > output.limit || size > output.limit - overhead) {
                throw std::invalid_argument("Trino projection row exceeds the output buffer");
            }
            if (size > output.limit - bytes) {
                publish();
                columns = protocol::empty_projection(rows.columns);
                count = 0;
                bytes = overhead;
            }
            protocol::append_projection_row(columns, rows.columns, row);
            bytes += size;
            ++count;
        }
        publish();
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

void ScanTask::open_scan(iceberg::Split split)
{
    const auto partitions = plan::bind_partition_values(plan_, split);
    authorize_parquet(split.path, split.file_size, warehouse_, s3_prefix_);
    for (auto& file : split.position_deletes) {
        authorize_parquet(file.path, file.file_size, warehouse_, s3_prefix_);
    }
    auto connection = scan_connection_ ? scan_connection_->handle : connection_;
    if (scan_aggregation_plan_) {
        scan_aggregation_ = std::make_unique<ScanAggregationPipeline>(
            connection, split, plan_, partitions, *scan_aggregation_plan_);
        return;
    }
    scan_ = std::make_unique<iceberg::ParquetScan>(connection, split, plan_.columns, plan_.predicate, partitions, plan_.like);
}

ScanState ScanTask::consume_join_output(const iceberg::ProjectedRows& rows)
{
    if (intermediate_aggregation_) {
        intermediate_aggregation_->add(rows);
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
    if (!join_pipeline_) {
        const auto& plan = *join_pipeline_plan_;
        if (plan.materialize_broadcasts) {
            if (!broadcast_connection_) {
                broadcast_connection_ = std::make_unique<ScanConnection>(database_);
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
    for (std::size_t channel = 0; channel < join_pipeline_plan_->sources.size(); ++channel) {
        if (join_pipeline_plan_->materializes(channel)) continue;
        auto& stream = join_pipeline_->source(channel);
        if (!stream.waiting()) continue;
        const auto& source = join_pipeline_plan_->sources[channel];
        if (!source.fragment.empty()) {
            if (std::any_of(remotes_.begin(), remotes_.end(), [&](const auto& remote) { return join_channel(remote) == channel; })) {
                return ScanState::ready_for_remote;
            }
        } else {
            if (!scan_ && !local_splits_.empty()) {
                auto split = std::move(local_splits_.front());
                local_splits_.pop_front();
                open_scan(std::move(split));
            }
            if (scan_) {
                if (auto rows = scan_->next_columns(protocol::result_buffer_bytes)) {
                    if (plan_.scan_filter || !plan_.scan_constraints.empty() || !plan_.scan_output.empty()) {
                        rows = filter_scan(*rows);
                    }
                    if (rows->count != 0) stream.push(std::move(*rows));
                } else {
                    scan_.reset();
                }
                return ScanState::running;
            }
        }
        if (splits_.source_sealed(source.node)) stream.finish();
        else waiting_for_split = true;
    }
    using Status = engine::QueryPipeline::Status;
    switch (join_pipeline_->step()) {
        case Status::running: return ScanState::running;
        case Status::waiting: {
            // 立即处理新挂起的 source。其余等待沿用 DuckDB 的有界调度延迟。
            if (!waiting_for_split && join_pipeline_->waiting()) return ScanState::running;
            return ScanState::waiting_for_scan;
        }
        case Status::output: return consume_join_output(join_pipeline_->output());
        case Status::finished:
            join_pipeline_.reset();
            broadcast_connection_.reset();
            pipeline_joins_ = plan_.joins.size();
            return ScanState::running;
    }
    throw std::logic_error("Unknown DuckDB Join state");
}

ScanState ScanTask::step()
{
    if (state_ == ScanState::draining || state_ == ScanState::finished || state_ == ScanState::canceled ||
        state_ == ScanState::failed) {
        return state_;
    }
    try {
        if (pending_) {
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if (remote_response_) {
            return state_ = consume_remote();
        }
        if (!plan_.joins.empty() || !plan_.remote_fragment.empty() || plan_.remote_projection) {
            while (auto next = splits_.try_pop()) {
                if (auto* local = std::get_if<protocol::IcebergSplit>(&next->split)) {
                    local_splits_.push_back(std::move(local->file));
                    continue;
                }
                auto remote = std::get<protocol::RemoteSplit>(std::move(next->split));
                if (plan_.remote_projection && ordered_projection_) {
                    ordered_projection_->add_source(remote.producer);
                }
                RemoteInput input{std::move(remote)};
                if (!plan_.joins.empty()) {
                    const auto binding = join_split_input(plan_, next->plan_node);
                    input.join_index = binding.index;
                    input.left = binding.left;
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
            if (final_aggregation_plan_ && !final_aggregation_finished_) {
                if (!final_aggregation_) {
                    final_aggregation_ = std::make_unique<FinalAggregationPipeline>(
                        connection_, *final_aggregation_plan_, plan_.grouped_aggregation->input_layout);
                }
                if (final_aggregation_->input().waiting()) {
                    if (!remotes_.empty()) return state_ = ScanState::ready_for_remote;
                    if (!splits_.input_complete()) return state_ = ScanState::waiting_for_input;
                    final_aggregation_->input().finish();
                }
                using Status = engine::QueryPipeline::Status;
                switch (final_aggregation_->step()) {
                    case Status::running: return state_ = ScanState::running;
                    case Status::waiting:
                        // 优先处理等待输入的 source，其他 DuckDB 步骤沿用有界延迟。
                        return state_ = final_aggregation_->input().waiting()
                            ? ScanState::running : ScanState::waiting_for_scan;
                    case Status::output:
                        publish_projection(project_rows(final_aggregation_->output(), final_aggregation_plan_->output));
                        return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
                    case Status::finished:
                        final_aggregation_.reset();
                        final_aggregation_finished_ = true;
                        return state_ = ScanState::running;
                }
            }
            if (!remotes_.empty()) {
                return state_ = next_remote() == remotes_.end() ? ScanState::waiting_for_input : ScanState::ready_for_remote;
            }
            if (!scan_ && !local_splits_.empty()) {
                auto split = std::move(local_splits_.front());
                local_splits_.pop_front();
                open_scan(std::move(split));
            }
        } else if (!scan_ && !scan_aggregation_) {
            if (auto next = splits_.try_pop()) {
                open_scan(std::get<protocol::IcebergSplit>(std::move(next->split)).file);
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
                    scan_aggregation_.reset();
                    return state_ = ScanState::running;
            }
        }
        if (scan_) {
            if (!plan_.joins.empty()) {
                if (const auto rows = scan_->next_columns(results_.front()->limit)) {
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
                    scan_.reset();
                }
                return state_ = ScanState::running;
            }
            if (grouped_aggregation_) {
                if (const auto rows = scan_->next_columns(results_.front()->limit)) {
                    grouped_aggregation_->add(*rows);
                } else {
                    scan_.reset();
                }
                return state_ = ScanState::running;
            }
            if (plan_.decimal_partial) {
                if (const auto rows = scan_->next_columns(results_.front()->limit)) {
                    decimal_sum_.add(*plan_.decimal_partial, *rows);
                } else {
                    scan_.reset();
                }
                return state_ = ScanState::running;
            }
            if (!plan_.scan_projection.empty()) {
                if (const auto rows = scan_->next_columns(results_.front()->limit)) {
                    if (plan_.scan_filter || !plan_.scan_constraints.empty()) {
                        publish_projection(project_rows(filter_scan(*rows), plan_.scan_projection));
                    } else {
                        publish_projection(project_rows(*rows, plan_.scan_projection));
                    }
                } else {
                    scan_.reset();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            if (!plan_.scan_output.empty()) {
                if (const auto rows = scan_->next_columns(results_.front()->limit)) {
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
                    scan_.reset();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            if (plan_.typed_projection) {
                if (const auto rows = scan_->next_columns(results_.front()->limit)) {
                    publish_projection(*rows);
                } else {
                    scan_.reset();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            const auto rows = scan_->next();
            if (!rows) {
                scan_.reset();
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
        if (broadcast_) {
            broadcast_->finish();
            state_ = ScanState::draining;
            settle_broadcast();
            return state_;
        }
        if (!plan_.round_robin || arbitrary_pages_.empty()) {
            for (auto& output : results_) {
                output->buffer.finish();
            }
        }
        return state_ = ScanState::draining;
    } catch (const ResourceLimitExceeded& failure) {
        resource_failure_ = failure.what();
        release();
        state_ = ScanState::failed;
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
    if (broadcast_) {
        return broadcast_->read(partition, token, max_bytes);
    }
    if (!closed_tokens_.empty()) {
        const auto first = closed_tokens_.at(partition);
        // 终态仍沿用已销毁缓冲区的 token 和重复读取合同。
        return token < first ? exchange::ReadResult{token, token, false, {}}
                             : exchange::ReadResult{first, first, true, {}};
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
    if (state_ == ScanState::finished || state_ == ScanState::failed || state_ == ScanState::canceled) {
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

void ScanTask::release()
{
    if (broadcast_) {
        broadcast_->abort();
    }
    scan_.reset();
    scan_aggregation_.reset();
    final_aggregation_.reset();
    join_pipeline_.reset();
    broadcast_inputs_.clear();
    broadcast_connection_.reset();
    scan_connection_.reset();
    joins_.clear();
    ordered_projection_.reset();
    grouped_aggregation_.reset();
    upstream_aggregation_.reset();
    intermediate_aggregation_.reset();
    finalize_local_aggregation_.reset();
    arbitrary_pages_.clear();
    arbitrary_bytes_ = 0;
    remotes_.clear();
    remote_response_.reset();
    local_splits_.clear();
    std::unordered_set<std::optional<std::int64_t>>().swap(distinct_);
    decltype(groups_)().swap(groups_);
    splits_.cancel();
    for (const auto& output : results_) {
        closed_tokens_.push_back(output->buffer.first_token());
    }
    results_.clear();
}

void ScanTask::cancel()
{
    if (state_ != ScanState::finished && state_ != ScanState::failed && state_ != ScanState::canceled) {
        release();
        state_ = ScanState::canceled;
    }
}

}
