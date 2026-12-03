#include "task/scan_task.hpp"

#include "exchange/bigint_partition.hpp"

#include <algorithm>
#include <stdexcept>

namespace xduckdb::task {
namespace {

using Operation = protocol::BigintScanPlan::Operation;

protocol::BigintScanPlan read_plan(std::string_view first_update, std::string_view catalog_id, bool static_s3)
{
    const auto update = protocol::decode_iceberg_task_update(first_update, catalog_id, static_s3);
    if (!update.fragment) {
        throw std::invalid_argument("The first Trino task update must carry a Fragment");
    }
    return protocol::decode_bigint_scan_plan(*update.fragment, catalog_id);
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

ScanTask::ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
                   std::string_view first_update, std::size_t buffer_bytes, std::string task_id, FetchRemote fetch,
                   std::string s3_prefix)
    : connection_(connection), catalog_id_(std::move(catalog_id)),
      warehouse_(std::filesystem::canonical(warehouse)), plan_(read_plan(first_update, catalog_id_, !s3_prefix.empty())),
      splits_(plan_.join ? std::unordered_set<std::string>{plan_.join->left.node, plan_.join->right.node}
                         : std::unordered_set<std::string>{plan_.source}),
      task_id_(std::move(task_id)), fetch_(std::move(fetch)), s3_prefix_(std::move(s3_prefix))
{
    if (!connection_ || !std::filesystem::is_directory(warehouse_)) {
        throw std::invalid_argument("Expected a DuckDB connection and a fixture warehouse directory");
    }
    if ((plan_.join || !plan_.remote_fragment.empty()) && (!fetch_ || std::count(task_id_.begin(), task_id_.end(), '.') != 3)) {
        throw std::invalid_argument("RemoteSource requires a Trino node and task ID");
    }
    const auto partitions = plan_.buckets.empty() ? 1 : *std::max_element(plan_.buckets.begin(), plan_.buckets.end()) + 1;
    closed_tokens_.reserve(partitions);
    for (std::uint32_t partition = 0; partition < partitions; ++partition) {
        results_.push_back(std::make_unique<Output>(buffer_bytes / partitions));
    }
    update(first_update);
}

std::vector<std::string_view> ScanTask::sources() const
{
    if (plan_.join) {
        return {plan_.join->left.node, plan_.join->right.node};
    }
    return {plan_.source};
}

void ScanTask::update(std::string_view request)
{
    update_output(request);
    const auto update = protocol::decode_iceberg_task_update(request, catalog_id_, !s3_prefix_.empty());
    const auto query = task_id_.substr(0, task_id_.find('.'));
    for (const auto& assignment : update.assignments) {
        std::string_view fragment = plan_.remote_fragment;
        if (plan_.join) {
            const auto& join = *plan_.join;
            if (assignment.plan_node == join.left.node) {
                fragment = join.left.fragment;
            } else if (assignment.plan_node == join.right.node) {
                fragment = join.right.fragment;
            } else {
                throw std::invalid_argument("Unexpected join source node");
            }
        }
        const auto producer_prefix = query + "." + std::string(fragment) + ".";
        for (const auto& split : assignment.splits) {
            const auto remote = std::get_if<protocol::RemoteSplit>(&split);
            if ((remote != nullptr) != !fragment.empty() ||
                (remote && remote->producer.compare(0, producer_prefix.size(), producer_prefix) != 0)) {
                throw std::invalid_argument("Task split does not match its plan source");
            }
            if (remote) {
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
}

void ScanTask::update_output(std::string_view request) const
{
    if (protocol::decode_output_buffers(request).count != results_.size() + closed_tokens_.size()) {
        throw std::invalid_argument("Task output buffers do not match the fragment partitioning");
    }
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
            throw std::runtime_error("Native BIGINT grouped sum exceeded the per-Task key limit");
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

ScanState ScanTask::pull_remote()
{
    auto input = std::move(remotes_.front());
    remotes_.pop_front();
    std::optional<RemotePage> response;
    try {
        response = fetch_(input.split, input.token, input.instance);
    } catch (const std::overflow_error&) {
        numeric_overflow_ = true;
        throw;
    }
    if (!response || (response->rows.empty() && !response->complete)) {
        const auto now = std::chrono::steady_clock::now();
        if (input.wait_since && now - *input.wait_since > std::chrono::seconds(30)) {
            throw std::runtime_error("Trino RemoteSource made no progress for 30 seconds");
        }
        if (!input.wait_since) {
            input.wait_since = now;
        }
        if (response) {
            input.instance = response->instance;
        }
        remotes_.push_back(std::move(input));
        return ScanState::waiting_for_remote;
    }
    for (const auto& page : response->rows) {
        const auto required = plan_.join ? (input.left ? plan_.join->left.width : plan_.join->right.width)
                                        : (plan_.operation == Operation::final_group_sum ? 2 : 1);
        if (page.size() != required) {
            throw std::invalid_argument("RemoteSource BIGINT channel count differs from the fragment");
        }
        if (plan_.join) {
            join_->append(input.left, page);
        } else if (plan_.operation == Operation::final_group_sum) {
            group_rows(page);
        } else if (plan_.operation == Operation::final_sum) {
            sum_rows(page.front());
        } else {
            publish_rows(page);
        }
    }
    remote_bytes_ += response->bytes;
    if (!response->complete) {
        input.instance = response->instance;
        input.token = response->next_token;
        input.wait_since.reset();
        remotes_.push_back(std::move(input));
    }
    return ScanState::running;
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
    const bool distinct = plan_.operation == Operation::partial_distinct || plan_.operation == Operation::final_distinct;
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
            if (!distinct_.insert(value).second) {
                continue;
            }
            if (distinct_.size() > 262144) {
                throw std::runtime_error("Native BIGINT DISTINCT exceeded the per-Task key limit");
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
        if (plan_.join || !plan_.remote_fragment.empty()) {
            while (auto next = splits_.try_pop()) {
                remotes_.push_back({std::get<protocol::RemoteSplit>(std::move(next->split)),
                                    plan_.join && next->plan_node == plan_.join->left.node});
            }
            if (!remotes_.empty()) {
                if (plan_.join && !join_) {
                    join_ = std::make_unique<BigintJoin>(connection_, *plan_.join);
                }
                return state_ = pull_remote();
            }
        } else if (!scan_) {
            if (auto next = splits_.try_pop()) {
                auto& split = std::get<protocol::IcebergSplit>(next->split).file;
                const auto partitions = protocol::bind_partition_values(plan_, split);
                authorize_parquet(split.path, split.file_size, warehouse_, s3_prefix_);
                for (auto& file : split.position_deletes) {
                    authorize_parquet(file.path, file.file_size, warehouse_, s3_prefix_);
                }
                scan_ = std::make_unique<iceberg::ParquetScan>(connection_, split, plan_.columns, plan_.predicate, partitions);
            }
        }
        if (scan_) {
            if (plan_.varchar_projection) {
                auto& output = *results_.front();
                if (auto page = scan_->next_projection(output.limit)) {
                    output.pending.push_back({std::move(page->bytes), page->rows});
                    pending_ = true;
                } else {
                    scan_.reset();
                }
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            const auto rows = scan_->next();
            if (!rows) {
                scan_.reset();
            } else if (plan_.operation == Operation::partial_sum) {
                sum_rows(rows->front());
            } else if (plan_.operation == Operation::partial_group_sum) {
                group_rows(*rows);
            } else {
                publish_rows(*rows);
            }
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if (!splits_.input_complete()) {
            return state_ = ScanState::waiting_for_input;
        }
        if (plan_.join) {
            if (!join_) {
                join_ = std::make_unique<BigintJoin>(connection_, *plan_.join);
            }
            if (const auto rows = join_->next()) {
                publish_rows(*rows);
                return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
            }
            join_.reset();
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
        distinct_.clear();
        for (auto& output : results_) {
            output->buffer.finish();
        }
        return state_ = ScanState::draining;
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
    if (!closed_tokens_.empty()) {
        const auto first = closed_tokens_.at(partition);
        // 终态仍沿用已销毁缓冲区的 token 和重复读取合同。
        return token < first ? exchange::ReadResult{token, token, false, {}}
                             : exchange::ReadResult{first, first, true, {}};
    }
    return results_.at(partition)->buffer.read(token, max_bytes);
}

void ScanTask::acknowledge(std::uint32_t partition, std::uint64_t token)
{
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
    std::size_t bytes = 0;
    for (const auto& output : results_) {
        bytes += output->buffer.buffered_bytes();
    }
    return bytes;
}

void ScanTask::release()
{
    scan_.reset();
    join_.reset();
    remotes_.clear();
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
