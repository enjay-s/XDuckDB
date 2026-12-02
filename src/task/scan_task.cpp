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
                   std::string_view first_update, std::size_t buffer_bytes)
    : connection_(connection), catalog_id_(std::move(catalog_id)),
      warehouse_(std::filesystem::canonical(warehouse)), plan_(read_plan(first_update, catalog_id_)),
      splits_({plan_.source}), results_(buffer_bytes)
{
    if (!connection_ || !std::filesystem::is_directory(warehouse_)) {
        throw std::invalid_argument("Expected a DuckDB connection and a fixture warehouse directory");
    }
    update(first_update);
}

void ScanTask::update(std::string_view request)
{
    splits_.apply(protocol::decode_iceberg_task_update(request, catalog_id_));
}

ScanState ScanTask::step()
{
    if (state_ == ScanState::draining || state_ == ScanState::finished || state_ == ScanState::canceled ||
        state_ == ScanState::failed) {
        return state_;
    }
    try {
        if (pending_page_.empty()) {
            if (!scan_) {
                auto next = splits_.try_pop();
                if (!next) {
                    if (splits_.input_complete()) {
                        results_.finish();
                        return state_ = ScanState::draining;
                    }
                    return state_ = ScanState::waiting_for_input;
                }
                auto& split = next->split.file;
                const auto file = authorized_file(warehouse_, split.path);
                if (std::filesystem::file_size(file) != split.file_size) {
                    throw std::invalid_argument("Parquet file size differs from the Iceberg split");
                }
                split.path = file.string();
                scan_ = std::make_unique<iceberg::BigintScan>(connection_, split, plan_.field_id);
            }
            const auto rows = scan_->next();
            if (!rows) {
                scan_.reset();
                return state_ = ScanState::running;
            }
            if (rows->empty()) {
                return state_ = ScanState::running;
            }
            pending_page_ = protocol::encode_bigint_page(*rows);
            pending_rows_ = rows->size();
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
        state_ = ScanState::finished;
    } else if (state_ != ScanState::finished && state_ != ScanState::failed) {
        cancel();
    }
}

void ScanTask::cancel()
{
    if (state_ != ScanState::finished && state_ != ScanState::failed) {
        scan_.reset();
        pending_page_.clear();
        splits_.cancel();
        results_.destroy();
        state_ = ScanState::canceled;
    }
}

}
