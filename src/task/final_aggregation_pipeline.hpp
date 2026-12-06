#pragma once

#include "engine/query_pipeline.hpp"
#include "engine/remote_page_stream.hpp"
#include "plan/fragment.hpp"

namespace xduckdb::task {

struct FinalAggregationPlan {
    std::string sql;
    std::vector<protocol::BlockType> intermediate;
    std::vector<plan::ProjectionBinding> output;

    static std::optional<FinalAggregationPlan> bind(const plan::BigintScanPlan& plan);
    static std::optional<FinalAggregationPlan> bind_group(const plan::GroupedAggregationPlan& group,
                                                         const std::string& relation);
    static void register_functions(duckdb_connection connection);
};

class FinalAggregationPipeline {
public:
    FinalAggregationPipeline(duckdb_connection connection, const FinalAggregationPlan& plan,
                             const std::vector<protocol::BlockType>& input_layout);

    engine::RemotePageStream& input() { return input_; }
    engine::QueryPipeline::Status step() { return pipeline_.step(); }
    iceberg::ProjectedRows output() const { return pipeline_.output(plan_.intermediate); }

private:
    const FinalAggregationPlan& plan_;
    engine::RemotePageStream input_;
    engine::QueryPipeline pipeline_;
};

}
