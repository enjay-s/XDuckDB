#include "task/scan_task.hpp"

#include "protocol/bigint_page.hpp"

#include <stdexcept>

namespace xduckdb::task {
namespace {

protocol::BigintScanPlan read_plan(std::string_view first_update, std::string_view catalog_id)
{
    const auto update = protocol::decode_iceberg_task_update(first_update, catalog_id);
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

}

ScanTask::ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
                   std::string_view first_update, std::size_t buffer_bytes, std::string task_id, FetchRemote fetch)
    : connection_(connection), catalog_id_(std::move(catalog_id)),
      warehouse_(std::filesystem::canonical(warehouse)), plan_(read_plan(first_update, catalog_id_)),
      splits_({plan_.source}), results_(buffer_bytes), task_id_(std::move(task_id)), fetch_(std::move(fetch))
{
    if (!connection_ || !std::filesystem::is_directory(warehouse_)) {
        throw std::invalid_argument("Expected a DuckDB connection and a fixture warehouse directory");
    }
    if (plan_.operation == protocol::BigintScanPlan::Operation::final_sum && (!fetch_ || task_id_.find('.') == std::string::npos)) {
        throw std::invalid_argument("RemoteSource requires a Trino node and task ID");
    }
    update(first_update);
}

void ScanTask::update(std::string_view request)
{
    const auto update = protocol::decode_iceberg_task_update(request, catalog_id_);
    const bool remote_source = plan_.operation == protocol::BigintScanPlan::Operation::final_sum;
    const auto query = task_id_.substr(0, task_id_.find('.'));
    const auto producer_prefix = query + "." + plan_.remote_fragment + ".";
    for (const auto& assignment : update.assignments) {
        for (const auto& split : assignment.splits) {
            const auto remote = std::get_if<protocol::RemoteSplit>(&split);
            if (remote_source != (remote != nullptr) ||
                (remote && remote->producer.compare(0, producer_prefix.size(), producer_prefix) != 0)) {
                throw std::invalid_argument("Task split does not match its plan source");
            }
        }
    }
    splits_.apply(update);
}

void ScanTask::sum_rows(const protocol::BigintColumn& rows)
{
    for (const auto value : rows) {
        if (value) {
            std::int64_t next;
            if (__builtin_add_overflow(sum_.value_or(0), *value, &next)) {
                numeric_overflow_ = true;
                throw std::overflow_error("Trino BIGINT sum overflow");
            }
            sum_ = next;
        }
    }
}

ScanState ScanTask::pull_remote()
{
    std::optional<RemotePage> response;
    try {
        response = fetch_(*remote_, remote_token_, remote_instance_);
    } catch (const std::overflow_error&) {
        numeric_overflow_ = true;
        throw;
    }
    if (!response || (response->rows.empty() && !response->complete)) {
        const auto now = std::chrono::steady_clock::now();
        if (remote_wait_ && now - *remote_wait_ > std::chrono::seconds(30)) {
            throw std::runtime_error("Trino RemoteSource made no progress for 30 seconds");
        }
        if (!remote_wait_) {
            remote_wait_ = now;
        }
        if (response) {
            remote_instance_ = response->instance;
        }
        return ScanState::waiting_for_remote;
    }
    remote_wait_.reset();
    for (const auto& rows : response->rows) {
        sum_rows(rows);
    }
    remote_bytes_ += response->bytes;
    remote_instance_ = response->instance;
    remote_token_ = response->next_token;
    if (response->complete) {
        remote_.reset();
        return ScanState::running;
    }
    return ScanState::running;
}

ScanState ScanTask::step()
{
    if (state_ == ScanState::draining || state_ == ScanState::finished || state_ == ScanState::canceled ||
        state_ == ScanState::failed) {
        return state_;
    }
    try {
        if (pending_page_.empty()) {
            if (remote_) {
                return state_ = pull_remote();
            }
            if (!scan_) {
                auto next = splits_.try_pop();
                if (!next) {
                    if (splits_.input_complete()) {
                        if (plan_.operation == protocol::BigintScanPlan::Operation::scan || sum_published_) {
                            results_.finish();
                            return state_ = ScanState::draining;
                        }
                        pending_page_ = protocol::encode_bigint_page({sum_});
                        pending_rows_ = 1;
                        sum_published_ = true;
                    } else {
                        return state_ = ScanState::waiting_for_input;
                    }
                } else if (auto remote = std::get_if<protocol::RemoteSplit>(&next->split)) {
                    remote_ = std::move(*remote);
                    remote_token_ = 0;
                    remote_instance_.clear();
                    return state_ = ScanState::running;
                } else {
                    auto& split = std::get<protocol::IcebergSplit>(next->split).file;
                    const auto file = authorized_file(warehouse_, split.path);
                    if (std::filesystem::file_size(file) != split.file_size) {
                        throw std::invalid_argument("Parquet file size differs from the Iceberg split");
                    }
                    split.path = file.string();
                    scan_ = std::make_unique<iceberg::BigintScan>(connection_, split, plan_.field_id);
                }
            }
            if (scan_) {
                const auto rows = scan_->next();
                if (!rows) {
                    scan_.reset();
                    return state_ = ScanState::running;
                }
                if (plan_.operation == protocol::BigintScanPlan::Operation::partial_sum) {
                    sum_rows(*rows);
                    return state_ = ScanState::running;
                }
                if (rows->empty()) {
                    return state_ = ScanState::running;
                }
                pending_page_ = protocol::encode_bigint_page(*rows);
                pending_rows_ = rows->size();
            }
        }
        if (!results_.try_push(pending_page_)) {
            return state_ = ScanState::blocked_on_output;
        }
        output_bytes_ += pending_page_.size();
        output_rows_ += pending_rows_;
        pending_page_.clear();
        return state_ = ScanState::running;
    } catch (...) {
        scan_.reset();
        remote_.reset();
        pending_page_.clear();
        splits_.cancel();
        results_.destroy();
        state_ = ScanState::failed;
        throw;
    }
}

exchange::ReadResult ScanTask::results(std::uint64_t token, std::size_t max_bytes)
{
    return results_.read(token, max_bytes);
}

void ScanTask::acknowledge(std::uint64_t token)
{
    results_.acknowledge(token);
}

void ScanTask::finish_results()
{
    if (state_ == ScanState::draining) {
        results_.destroy();
        splits_.cancel();
        state_ = ScanState::finished;
    } else if (state_ != ScanState::finished && state_ != ScanState::failed) {
        cancel();
    }
}

void ScanTask::cancel()
{
    if (state_ != ScanState::finished && state_ != ScanState::failed) {
        scan_.reset();
        remote_.reset();
        pending_page_.clear();
        splits_.cancel();
        results_.destroy();
        state_ = ScanState::canceled;
    }
}

}
