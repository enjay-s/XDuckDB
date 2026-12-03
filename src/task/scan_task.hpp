#pragma once

#include "exchange/result_buffer.hpp"
#include "iceberg/parquet_scan.hpp"
#include "protocol/bigint_page.hpp"
#include "task/bigint_join.hpp"
#include "task/split_queue.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace xduckdb::task {

enum class ScanState { waiting_for_input, running, waiting_for_remote, blocked_on_output, draining, finished, canceled, failed };

struct RemotePage {
    std::string instance;
    std::uint64_t next_token;
    bool complete;
    std::vector<protocol::BigintPage> rows;
    std::size_t bytes;
};

using FetchRemote = std::function<std::optional<RemotePage>(const protocol::RemoteSplit&, std::uint64_t, std::string_view)>;

// 由一个执行线程持有。调用方负责独占 DuckDB 连接和每次 step 的调度。
class ScanTask {
public:
    ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
             std::string_view first_update, std::size_t buffer_bytes, std::string task_id = {}, FetchRemote fetch = {},
             std::string s3_prefix = {});
    void update(std::string_view request);
    ScanState step();
    exchange::ReadResult results(std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint64_t token);
    void finish_results();
    void cancel();
    bool has_buffer(std::uint32_t partition) const { return partition < results_.size() || partition < closed_tokens_.size(); }
    exchange::ReadResult results(std::uint32_t partition, std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint32_t partition, std::uint64_t token);
    void finish_results(std::uint32_t partition);
    ScanState state() const { return state_; }
    std::size_t buffered_bytes() const;
    std::uint64_t output_bytes() const { return output_bytes_; }
    std::uint64_t output_rows() const { return output_rows_; }
    std::vector<std::string_view> sources() const;
    bool input_complete() const { return splits_.input_complete(); }
    std::uint64_t remote_bytes() const { return remote_bytes_; }
    bool numeric_overflow() const { return numeric_overflow_; }

private:
    struct Output {
        explicit Output(std::size_t bytes) : buffer(bytes), limit(bytes) {}
        exchange::ResultBuffer buffer;
        std::size_t limit;
        struct Page {
            std::string bytes;
            std::size_t rows;
        };
        std::deque<Page> pending;
        bool closed = false;
    };
    struct RemoteInput {
        protocol::RemoteSplit split;
        bool left = false;
        std::uint64_t token = 0;
        std::string instance;
        std::optional<std::chrono::steady_clock::time_point> wait_since;
    };
    ScanState pull_remote();
    void sum_rows(const protocol::BigintColumn& rows);
    void add_sum(std::optional<std::int64_t>& sum, std::optional<std::int64_t> value);
    void group_rows(const protocol::BigintPage& page);
    void publish_groups();
    void publish_rows(const protocol::BigintPage& page);
    bool flush_pages();
    void release();
    void update_output(std::string_view request) const;
    _duckdb_connection* connection_;
    std::string catalog_id_;
    std::filesystem::path warehouse_;
    protocol::BigintScanPlan plan_;
    SplitQueue splits_;
    std::vector<std::unique_ptr<Output>> results_;
    std::vector<std::uint64_t> closed_tokens_;
    std::string task_id_;
    FetchRemote fetch_;
    std::string s3_prefix_;
    std::unique_ptr<iceberg::ParquetScan> scan_;
    std::unique_ptr<BigintJoin> join_;
    std::deque<RemoteInput> remotes_;
    std::unordered_set<std::optional<std::int64_t>> distinct_;
    std::unordered_map<std::optional<std::int64_t>, std::optional<std::int64_t>> groups_;
    std::optional<std::int64_t> sum_;
    bool sum_published_ = false;
    bool numeric_overflow_ = false;
    bool pending_ = false;
    std::uint64_t output_bytes_ = 0;
    std::uint64_t output_rows_ = 0;
    std::uint64_t remote_bytes_ = 0;
    ScanState state_ = ScanState::waiting_for_input;
};

}
