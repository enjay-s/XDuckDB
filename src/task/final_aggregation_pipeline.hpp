#pragma once

#include "engine/query_pipeline.hpp"
#include "engine/remote_page_stream.hpp"
#include "plan/fragment.hpp"

namespace xduckdb::task {

// 最终聚合 pipeline 的 SQL、上游中间 Block 布局和最终输出投影。
struct FinalAggregationPlan {
    // sql 消费 RemoteSource 状态列，intermediate 是上游 Trino Block 布局，output 描述最终投影。
    std::string sql;
    std::vector<protocol::BlockType> intermediate;
    std::vector<plan::ProjectionBinding> output;

    // 从普通最终聚合 Fragment 绑定 SQL 和输出投影；计划形态不受支持时返回 nullopt。
    static std::optional<FinalAggregationPlan> bind(const plan::BigintScanPlan& plan);
    // 从分组聚合计划绑定 FINAL 聚合，relation 是该 Task 内已登记的 RemoteSource 表名。
    static std::optional<FinalAggregationPlan> bind_group(const plan::GroupedAggregationPlan& group,
                                                         const std::string& relation);
    // 在指定 DuckDB 连接上注册 DECIMAL 聚合状态合并函数；连接关闭前该函数和状态生命周期有效。
    static void register_functions(duckdb_connection connection);
};

}
