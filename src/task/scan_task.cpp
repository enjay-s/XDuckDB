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

void authorize_split(iceberg::Split& split, const std::filesystem::path& warehouse, std::string_view s3_prefix)
{
    if (split.path.compare(0, 5, "s3://") == 0) {
        const auto suffix = std::string_view(split.path).substr(std::min(split.path.size(), s3_prefix.size()));
        if (s3_prefix.empty() || split.path.compare(0, s3_prefix.size(), s3_prefix) != 0 ||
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
    const auto file = authorized_file(warehouse, split.path);
    if (std::filesystem::file_size(file) != split.file_size) {
        throw std::invalid_argument("Parquet file size differs from the Iceberg split");
    }
    split.path = file.string();
}

}

ScanTask::ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
                   std::string_view first_update, std::size_t buffer_bytes, std::string task_id, FetchRemote fetch,
                   std::string s3_prefix)
    : connection_(connection), catalog_id_(std::move(catalog_id)),
      warehouse_(std::filesystem::canonical(warehouse)), plan_(read_plan(first_update, catalog_id_, !s3_prefix.empty())),
      splits_({plan_.source}), task_id_(std::move(task_id)), fetch_(std::move(fetch)), s3_prefix_(std::move(s3_prefix))
{
    if (!connection_ || !std::filesystem::is_directory(warehouse_)) {
        throw std::invalid_argument("Expected a DuckDB connection and a fixture warehouse directory");
    }
    if (!plan_.remote_fragment.empty() && (!fetch_ || task_id_.find('.') == std::string::npos)) {
        throw std::invalid_argument("RemoteSource requires a Trino node and task ID");
    }
    const auto partitions = plan_.buckets.empty() ? 1 : *std::max_element(plan_.buckets.begin(), plan_.buckets.end()) + 1;
    for (std::uint32_t partition = 0; partition < partitions; ++partition) {
        results_.push_back(std::make_unique<Output>(buffer_bytes / partitions));
    }
    update(first_update);
}

void ScanTask::update(std::string_view request)
{
    update_output(request);
    const auto update = protocol::decode_iceberg_task_update(request, catalog_id_, !s3_prefix_.empty());
    const bool remote_source = !plan_.remote_fragment.empty();
    const auto query = task_id_.substr(0, task_id_.find('.'));
    const auto producer_prefix = query + "." + plan_.remote_fragment + ".";
    for (const auto& assignment : update.assignments) {
        for (const auto& split : assignment.splits) {
            const auto remote = std::get_if<protocol::RemoteSplit>(&split);
            if (remote_source != (remote != nullptr) ||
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
    if (protocol::decode_output_buffers(request).count != results_.size()) {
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
    std::vector<protocol::BigintPage> pages(results_.size(), protocol::BigintPage(2));
    // 小页可放入最窄的输出分区预算。
    for (std::size_t count = 0; count < 1024 && !groups_.empty(); ++count) {
        const auto it = groups_.begin();
        const auto partition = plan_.buckets.empty() ? 0 : exchange::bigint_partition(it->first, plan_.buckets);
        if (!results_[partition]->closed) {
            pages[partition][0].push_back(it->first);
            pages[partition][1].push_back(it->second);
        }
        groups_.erase(it);
    }
    for (std::size_t partition = 0; partition < results_.size(); ++partition) {
        if (!pages[partition][0].empty()) {
            auto& output = *results_[partition];
            output.pending = protocol::encode_bigint_columns(pages[partition]);
            output.pending_rows = pages[partition][0].size();
            pending_ = true;
        }
    }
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
    protocol::BigintColumn combined;
    for (const auto& page : response->rows) {
        const auto required = plan_.operation == Operation::final_group_sum ? 2 : 1;
        if (page.size() != required) {
            throw std::invalid_argument("RemoteSource BIGINT channel count differs from the fragment");
        }
        if (plan_.operation == Operation::final_group_sum) {
            group_rows(page);
        } else if (plan_.operation == Operation::final_sum) {
            sum_rows(page.front());
        } else {
            combined.insert(combined.end(), page.front().begin(), page.front().end());
        }
    }
    publish_rows(combined);
    remote_bytes_ += response->bytes;
    if (!response->complete) {
        input.instance = response->instance;
        input.token = response->next_token;
        input.wait_since.reset();
        remotes_.push_back(std::move(input));
    }
    return ScanState::running;
}

void ScanTask::publish_rows(const protocol::BigintColumn& rows)
{
    if (rows.empty()) {
        return;
    }
    std::vector<protocol::BigintColumn> columns(results_.size());
    for (const auto value : rows) {
        if (plan_.operation == Operation::partial_distinct || plan_.operation == Operation::final_distinct) {
            if (!distinct_.insert(value).second) {
                continue;
            }
            if (distinct_.size() > 262144) {
                throw std::runtime_error("Native BIGINT DISTINCT exceeded the per-Task key limit");
            }
        }
        const auto partition = plan_.buckets.empty() ? 0 : exchange::bigint_partition(value, plan_.buckets);
        if (!results_[partition]->closed) {
            columns[partition].push_back(value);
        }
    }
    for (std::size_t partition = 0; partition < columns.size(); ++partition) {
        if (!columns[partition].empty()) {
            auto& output = *results_[partition];
            output.pending = protocol::encode_bigint_page(columns[partition]);
            output.pending_rows = columns[partition].size();
            pending_ = true;
        }
    }
}

bool ScanTask::flush_pages()
{
    pending_ = false;
    for (auto& output : results_) {
        if (output->pending.empty()) {
            continue;
        }
        if (!output->buffer.try_push(output->pending)) {
            pending_ = true;
            continue;
        }
        output_bytes_ += output->pending.size();
        output_rows_ += output->pending_rows;
        output->pending.clear();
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
        if (!plan_.remote_fragment.empty()) {
            while (auto next = splits_.try_pop()) {
                remotes_.push_back({std::get<protocol::RemoteSplit>(std::move(next->split))});
            }
            if (!remotes_.empty()) {
                return state_ = pull_remote();
            }
        } else if (!scan_) {
            if (auto next = splits_.try_pop()) {
                auto& split = std::get<protocol::IcebergSplit>(next->split).file;
                authorize_split(split, warehouse_, s3_prefix_);
                scan_ = std::make_unique<iceberg::BigintScan>(connection_, split, plan_.field_ids, plan_.predicate);
            }
        }
        if (scan_) {
            const auto rows = scan_->next();
            if (!rows) {
                scan_.reset();
            } else if (plan_.operation == Operation::partial_sum) {
                sum_rows(rows->front());
            } else if (plan_.operation == Operation::partial_group_sum) {
                group_rows(*rows);
            } else if (rows->size() > 1 && !rows->front().empty()) {
                auto& output = *results_.front();
                output.pending = protocol::encode_bigint_columns(*rows);
                output.pending_rows = rows->front().size();
                pending_ = true;
            } else {
                publish_rows(rows->front());
            }
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if (!splits_.input_complete()) {
            return state_ = ScanState::waiting_for_input;
        }
        if (!groups_.empty()) {
            publish_groups();
            return state_ = flush_pages() ? ScanState::running : ScanState::blocked_on_output;
        }
        if ((plan_.operation == Operation::partial_sum || plan_.operation == Operation::final_sum) && !sum_published_) {
            publish_rows({sum_});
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
    return results_.at(partition)->buffer.read(token, max_bytes);
}

void ScanTask::acknowledge(std::uint32_t partition, std::uint64_t token)
{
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
    remotes_.clear();
    std::unordered_set<std::optional<std::int64_t>>().swap(distinct_);
    decltype(groups_)().swap(groups_);
    splits_.cancel();
    for (auto& output : results_) {
        output->pending.clear();
        output->buffer.destroy();
    }
}

void ScanTask::cancel()
{
    if (state_ != ScanState::finished && state_ != ScanState::failed) {
        release();
        state_ = ScanState::canceled;
    }
}

}
