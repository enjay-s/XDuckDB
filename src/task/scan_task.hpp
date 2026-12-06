#pragma once

#include "exchange/broadcast_buffer.hpp"
#include "exchange/result_buffer.hpp"
#include "engine/temporary_table.hpp"
#include "iceberg/parquet_scan.hpp"
#include "protocol/bigint_page.hpp"
#include "task/bigint_join.hpp"
#include "task/decimal_sum.hpp"
#include "task/final_aggregation_pipeline.hpp"
#include "task/grouped_aggregation.hpp"
#include "task/ordered_projection.hpp"
#include "task/scan_aggregation_pipeline.hpp"
#include "task/split_queue.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

struct _duckdb_database;

namespace xduckdb::task {

enum class ScanState { waiting_for_input, running, ready_for_remote, waiting_for_remote, waiting_for_scan,
                       blocked_on_output, draining, finished, canceled, failed };

struct RemotePage {
    std::string instance;
    std::uint64_t next_token;
    bool complete;
    std::string body;
};

struct RemoteFetch {
    std::optional<RemotePage> page;
    std::string retry_reason;
};

using FetchRemote = std::function<RemoteFetch(const protocol::RemoteSplit&, std::uint64_t, std::string_view)>;

// 由一个执行线程持有。调用方负责独占 DuckDB 连接和每次 step 的调度。
class ScanTask {
public:
    ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
             std::string_view first_update, std::size_t buffer_bytes, std::string task_id = {}, FetchRemote fetch = {},
             std::string s3_prefix = {}, _duckdb_database* database = nullptr, bool scan_aggregation = false,
             bool final_aggregation = false, bool join_pipeline = false);
    ~ScanTask();
    void update(std::string_view request);
    ScanState step();
    // I/O 执行者只负责取页，解码和算子推进仍由计算执行者负责。
    void fetch_remote_page(std::unique_lock<std::mutex>& state_lock);
    exchange::ReadResult results(std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint64_t token);
    void finish_results();
    void cancel();
    bool has_buffer(std::uint32_t partition) const;
    exchange::ReadResult results(std::uint32_t partition, std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint32_t partition, std::uint64_t token);
    void finish_results(std::uint32_t partition);
    ScanState state() const { return state_; }
    std::size_t buffered_bytes() const;
    std::uint64_t output_bytes() const { return output_bytes_; }
    std::uint64_t output_rows() const { return output_rows_; }
    std::vector<std::string_view> sources() const;
    bool input_complete() const { return splits_.input_complete(); }
    std::uint64_t scan_aggregation_splits() const { return scan_aggregation_splits_; }
    bool final_aggregation_finished() const { return final_aggregation_finished_; }
    std::size_t pipeline_joins() const { return pipeline_joins_; }
    std::size_t pipeline_aggregations() const
    {
        return pipeline_joins_ && join_pipeline_plan_ ? join_pipeline_plan_->aggregations : 0;
    }
    bool join_aggregation_finished() const
    {
        return pipeline_joins_ && join_pipeline_plan_ && join_pipeline_plan_->partial_aggregation;
    }
    bool join_input_aggregation_finished() const
    {
        return pipeline_joins_ && join_pipeline_plan_ && join_pipeline_plan_->aggregate_input;
    }
    std::uint64_t remote_bytes() const { return remote_bytes_; }
    bool numeric_overflow() const { return numeric_overflow_; }
    bool division_by_zero() const { return division_by_zero_; }
    const std::string& exchange_timeout() const { return exchange_timeout_; }
    const std::string& resource_failure() const { return resource_failure_; }
    const char* output_buffer_type() const;
    bool can_add_buffers() const { return broadcast_ && broadcast_->can_add_buffers(); }

private:
    struct ScanConnection;
    struct JoinExecution;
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
        std::optional<std::chrono::steady_clock::time_point> transport_failure_since;
        std::size_t join_index = 0;
    };
    struct RemoteResponse {
        RemoteInput input;
        RemoteFetch fetch;
        std::exception_ptr failure;
    };
    BigintJoin& join_at(std::size_t index);
    std::deque<RemoteInput>::iterator next_remote();
    static std::size_t join_channel(const RemoteInput& input);
    ScanState step_join_pipeline();
    ScanState consume_join_output(const iceberg::ProjectedRows& rows);
    ScanState consume_remote();
    void open_scan(iceberg::Split split);
    void sum_rows(const protocol::BigintColumn& rows);
    void add_sum(std::optional<std::int64_t>& sum, std::optional<std::int64_t> value);
    void group_rows(const protocol::BigintPage& page);
    void publish_groups();
    void consume_bigint_scan(const protocol::BigintPage& page);
    iceberg::ProjectedRows filter_scan(const iceberg::ProjectedRows& rows) const;
    iceberg::ProjectedRows project_rows(const iceberg::ProjectedRows& rows,
                                        const std::vector<plan::ProjectionBinding>& bindings);
    void publish_rows(const protocol::BigintPage& page);
    void publish_projection(const iceberg::ProjectedRows& rows);
    bool publish_ordered();
    bool flush_pages();
    void release();
    void settle_broadcast();
    _duckdb_connection* connection_;
    _duckdb_database* database_;
    std::string catalog_id_;
    std::filesystem::path warehouse_;
    plan::BigintScanPlan plan_;
    SplitQueue splits_;
    std::vector<std::unique_ptr<Output>> results_;
    std::vector<std::uint64_t> closed_tokens_;
    std::optional<exchange::BroadcastBuffer> broadcast_;
    std::string task_id_;
    FetchRemote fetch_;
    std::string s3_prefix_;
    std::unique_ptr<ScanConnection> scan_connection_;
    std::unique_ptr<iceberg::ParquetScan> scan_;
    std::optional<ScanAggregationPlan> scan_aggregation_plan_;
    std::unique_ptr<ScanAggregationPipeline> scan_aggregation_;
    std::uint64_t scan_aggregation_splits_ = 0;
    std::optional<FinalAggregationPlan> final_aggregation_plan_;
    std::unique_ptr<FinalAggregationPipeline> final_aggregation_;
    bool final_aggregation_finished_ = false;
    std::optional<JoinPipelinePlan> join_pipeline_plan_;
    std::unique_ptr<ScanConnection> broadcast_connection_;
    std::vector<std::unique_ptr<engine::TemporaryTable>> broadcast_inputs_;
    std::vector<bool> scalar_broadcast_seen_;
    std::unique_ptr<JoinPipeline> join_pipeline_;
    std::size_t pipeline_joins_ = 0;
    std::vector<std::unique_ptr<JoinExecution>> joins_;
    std::size_t next_join_ = 0;
    std::unique_ptr<OrderedProjection> ordered_projection_;
    std::unique_ptr<GroupedAggregation> grouped_aggregation_;
    std::unique_ptr<GroupedAggregation> upstream_aggregation_;
    std::unique_ptr<GroupedAggregation> intermediate_aggregation_;
    std::unique_ptr<GroupedAggregation> finalize_local_aggregation_;
    std::uint64_t unique_id_prefix_ = 0;
    std::uint64_t next_unique_id_ = 0;
    std::deque<RemoteInput> remotes_;
    std::optional<RemoteResponse> remote_response_;
    std::deque<iceberg::Split> local_splits_;
    std::unordered_set<std::optional<std::int64_t>> distinct_;
    std::unordered_map<std::optional<std::int64_t>, std::optional<std::int64_t>> groups_;
    std::optional<std::int64_t> sum_;
    DecimalSum decimal_sum_;
    bool sum_published_ = false;
    bool numeric_overflow_ = false;
    bool division_by_zero_ = false;
    std::string exchange_timeout_;
    std::string resource_failure_;
    bool pending_ = false;
    std::deque<Output::Page> arbitrary_pages_;
    std::size_t arbitrary_bytes_ = 0;
    std::size_t output_budget_;
    std::uint64_t output_bytes_ = 0;
    std::uint64_t output_rows_ = 0;
    std::uint64_t remote_bytes_ = 0;
    ScanState state_ = ScanState::waiting_for_input;
};

}
