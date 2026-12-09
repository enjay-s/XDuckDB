#pragma once

#include "iceberg/parquet_scan.hpp"
#include "engine/query_pipeline.hpp"
#include "engine/remote_page_stream.hpp"
#include "plan/fragment.hpp"

#include <memory>

struct _duckdb_connection;

namespace xduckdb::task {

constexpr std::uint64_t unique_row_id_limit = std::uint64_t{1} << 40;

// 每个 Join Task 有独立 DuckDB 连接和两张临时输入表。
class BigintJoin {
public:
    BigintJoin(_duckdb_connection* connection, const plan::BigintJoinPlan& plan);
    ~BigintJoin();
    void append(bool left, const protocol::ProjectionPage& page);
    // 变长结果引用 DuckDB chunk，调用方在下一次 next() 前消费。
    std::optional<iceberg::ProjectedRows> next();

private:
    struct State;
    std::unique_ptr<State> state_;
};

struct JoinPipelinePlan {
    std::string sql;
    std::vector<plan::JoinInput> sources;
    std::vector<protocol::BlockType> output;
    bool aggregate_input = false;
    bool partial_aggregation = false;
    std::size_t aggregations = 0;
    bool materialize_broadcasts = false;

    bool materializes(std::size_t channel) const { return materialize_broadcasts && sources.at(channel).broadcast; }
    static std::string broadcast_table_name(std::size_t channel);
    static std::optional<JoinPipelinePlan> bind(const plan::BigintScanPlan& plan, bool partial_aggregation = false,
                                               std::int64_t unique_id_base = 0, bool final_aggregation = false);
};

class JoinPipeline {
public:
    JoinPipeline(duckdb_connection connection, const JoinPipelinePlan& plan);

    engine::RemotePageStream& source(std::size_t channel) { return *sources_.at(channel); }
    bool waiting() const;
    std::size_t retained_page_bytes() const;
    engine::RemotePageWork input_work() const;
    engine::QueryPipeline::Status step() { return pipeline_->step(); }
    iceberg::ProjectedRows output() const { return pipeline_->output(plan_.output); }

private:
    const JoinPipelinePlan& plan_;
    std::vector<std::unique_ptr<engine::RemotePageStream>> sources_;
    std::optional<engine::QueryPipeline> pipeline_;
};

}
