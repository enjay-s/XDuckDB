#pragma once

#include "engine/query_pipeline.hpp"
#include "engine/remote_page_stream.hpp"
#include "plan/fragment.hpp"

namespace xduckdb::task {

struct FinalAggregationPlan {
    // sql 消费 RemoteSource 状态列，intermediate 是上游 Trino Block 布局，output 描述最终投影。
    std::string sql;
    std::vector<protocol::BlockType> intermediate;
    std::vector<plan::ProjectionBinding> output;

    static std::optional<FinalAggregationPlan> bind(const plan::BigintScanPlan& plan);
    static std::optional<FinalAggregationPlan> bind_group(const plan::GroupedAggregationPlan& group,
                                                         const std::string& relation);
    static void register_functions(duckdb_connection connection);
};

}
