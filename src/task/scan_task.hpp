#pragma once

#include "exchange/result_buffer.hpp"
#include "iceberg/parquet_scan.hpp"
#include "task/split_queue.hpp"

#include <filesystem>

namespace xduckdb::task {

enum class ScanState { waiting_for_input, running, blocked_on_output, draining, finished, canceled, failed };

// 由一个执行线程持有。调用方负责独占 DuckDB 连接和每次 step 的调度。
class ScanTask {
public:
    ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
             std::string_view first_update, std::size_t buffer_bytes);
    void update(std::string_view request);
    ScanState step();
    exchange::ReadResult results(std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint64_t token);
    void finish_results();
    void cancel();
    ScanState state() const { return state_; }

private:
    _duckdb_connection* connection_;
    std::string catalog_id_;
    std::filesystem::path warehouse_;
    protocol::BigintScanPlan plan_;
    SplitQueue splits_;
    exchange::ResultBuffer results_;
    std::unique_ptr<iceberg::BigintScan> scan_;
    std::string pending_page_;
    ScanState state_ = ScanState::waiting_for_input;
};

}
