#pragma once

#include "exchange/result_buffer.hpp"
#include "iceberg/parquet_scan.hpp"
#include "protocol/bigint_page.hpp"
#include "task/split_queue.hpp"

#include <chrono>
#include <filesystem>
#include <functional>

namespace xduckdb::task {

enum class ScanState { waiting_for_input, running, waiting_for_remote, blocked_on_output, draining, finished, canceled, failed };

struct RemotePage {
    std::string instance;
    std::uint64_t next_token;
    bool complete;
    std::vector<protocol::BigintColumn> rows;
    std::size_t bytes;
};

using FetchRemote = std::function<std::optional<RemotePage>(const protocol::RemoteSplit&, std::uint64_t, std::string_view)>;

// 由一个执行线程持有。调用方负责独占 DuckDB 连接和每次 step 的调度。
class ScanTask {
public:
    ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
             std::string_view first_update, std::size_t buffer_bytes, std::string task_id = {}, FetchRemote fetch = {});
    void update(std::string_view request);
    ScanState step();
    exchange::ReadResult results(std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint64_t token);
    void finish_results();
    void cancel();
    ScanState state() const { return state_; }
    std::size_t buffered_bytes() const { return results_.buffered_bytes(); }
    std::uint64_t output_bytes() const { return output_bytes_; }
    std::uint64_t output_rows() const { return output_rows_; }
    const std::string& source() const { return plan_.source; }
    bool input_complete() const { return splits_.input_complete(); }
    std::uint64_t remote_bytes() const { return remote_bytes_; }
    bool numeric_overflow() const { return numeric_overflow_; }

private:
    ScanState pull_remote();
    void sum_rows(const protocol::BigintColumn& rows);
    _duckdb_connection* connection_;
    std::string catalog_id_;
    std::filesystem::path warehouse_;
    protocol::BigintScanPlan plan_;
    SplitQueue splits_;
    exchange::ResultBuffer results_;
    std::string task_id_;
    FetchRemote fetch_;
    std::unique_ptr<iceberg::BigintScan> scan_;
    std::optional<protocol::RemoteSplit> remote_;
    std::uint64_t remote_token_ = 0;
    std::string remote_instance_;
    std::optional<std::chrono::steady_clock::time_point> remote_wait_;
    std::optional<std::int64_t> sum_;
    bool sum_published_ = false;
    bool numeric_overflow_ = false;
    std::string pending_page_;
    std::uint64_t output_bytes_ = 0;
    std::uint64_t output_rows_ = 0;
    std::uint64_t remote_bytes_ = 0;
    std::size_t pending_rows_ = 0;
    ScanState state_ = ScanState::waiting_for_input;
};

}
