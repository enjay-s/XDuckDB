#pragma once

#include "engine/query_pipeline.hpp"
#include "iceberg/parquet_scan.hpp"
#include "iceberg/parquet_query.hpp"
#include "plan/fragment.hpp"

#include <functional>
#include <chrono>
#include <string_view>

namespace xduckdb::task {

// 在指定 DuckDB 连接上注册扫描聚合所需的 unscaled 和 DECIMAL PARTIAL 函数。
// 函数只注册到该连接，连接关闭后由 DuckDB 释放；注册失败抛出异常，由 Task 统一终态化。
void register_scan_aggregation_functions(duckdb_connection connection);

// 只绑定能整组等价执行的本地过滤。保留原始列序，无法绑定时仍由 Worker 逐行求值。
std::optional<iceberg::ParquetQuery> bind_parquet_filter(const plan::BigintScanPlan& plan);

struct UnscaledSql {
    // 未缩放 DECIMAL 表达式的 SQL 和结果精度；scale 由调用上下文另行处理。
    std::string sql;
    unsigned precision;
};

using UnscaledInput = std::function<std::optional<UnscaledSql>(const plan::ScalarExpression&)>;
// 把一个 DECIMAL 标量表达式绑定为 DuckDB 可执行的未缩放 SQL；无法表达时返回 nullopt。
std::optional<UnscaledSql> bind_unscaled_sql(const plan::ScalarExpression& expression, const UnscaledInput& input);
// 生成 PARTIAL 扫描聚合的输入关系和表达式 SQL，输出布局必须与 Trino 中间 Block 顺序一致。
std::optional<std::string> bind_partial_scan_input(const plan::GroupedAggregationPlan& group,
    const std::vector<iceberg::ColumnProjection>& columns, const std::vector<protocol::BlockType>& output,
    std::string_view relation);

struct ScanAggregationPlan {
    // 扫描聚合绑定结果：可下推查询约束、输出 Trino Block 布局和专用 pipeline 构造合同。
    // query 包含可下推的 Parquet 约束，output 是 Trino 聚合结果的物理布局。
    iceberg::ParquetQuery query;
    std::vector<protocol::BlockType> output;

    // 校验并绑定扫描聚合计划；缺少必要列、表达式或输出布局时返回 nullopt。
    static std::optional<ScanAggregationPlan> bind(const plan::BigintScanPlan& plan);
};

class ScanAggregationPipeline {
public:
    using Status = engine::QueryPipeline::Status;

    // 为一个 Iceberg split 构造扫描聚合 SQL；plan 描述完整 Task 计划中的聚合绑定。
    ScanAggregationPipeline(duckdb_connection connection, const iceberg::Split& split,
                            const plan::BigintScanPlan& input, const plan::PartitionValues& partitions,
                            const ScanAggregationPlan& plan);
    // Pipeline 持有外部连接、plan 引用和内部 DuckDB 查询状态，禁止复制和转移所有权。
    ScanAggregationPipeline(const ScanAggregationPipeline&) = delete;
    // 复制赋值会破坏连接和 pipeline 的唯一所有权，因此同样禁止。
    ScanAggregationPipeline& operator=(const ScanAggregationPipeline&) = delete;

    // 推进一次扫描聚合；SQL 尚未提交时先完成准备和流式执行。
    Status step();
    // 标记底层 DuckDB 查询是否已经成功提交。
    bool submitted() const { return pipeline_.has_value(); }
    // 返回聚合下推扫描选中 row group 和列的 footer 物理输入指标。
    iceberg::ParquetInputMetrics input_metrics() const { return input_metrics_; }
    // 读取当前输出 chunk，字符串视图在下一次 step 或销毁前有效。
    iceberg::ProjectedRows output() const;

private:
    const ScanAggregationPlan& plan_;
    std::optional<engine::QueryPipeline> pipeline_;
    iceberg::ParquetInputMetrics input_metrics_;
};

}
