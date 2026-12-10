#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"

struct _duckdb_database;

namespace xduckdb::task {

class GroupedAggregation {
public:
    // 根据已绑定的分组聚合计划创建本地聚合状态；database 用于需要共享 DuckDB 资源的路径。
    explicit GroupedAggregation(const plan::GroupedAggregationPlan& plan, _duckdb_database* database = nullptr);
    // 释放聚合状态和可能创建的 DuckDB 临时表；调用方必须先消费完最后一个 next() 批次。
    ~GroupedAggregation();
    // 加入一个输入批次，列布局必须匹配计划中的输入通道。
    void add(const iceberg::ProjectedRows& rows);
    // 加入聚合节点上的常量行，例如无分组键或常量投影。
    void add_constants(const std::vector<std::vector<plan::ExpressionConstant>>& rows);
    // 合并一个 Trino Page 中的部分聚合状态。
    void merge(std::string_view page);
    // 变长视图有效到下一次 next() 或销毁对象。
    // byte_limit 限制输出批次的逻辑载荷，用于对齐 HTTP 响应大小。
    std::optional<iceberg::ProjectedRows> next(std::size_t byte_limit);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
