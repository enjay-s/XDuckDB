#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"
#include "task/resource_limit.hpp"

struct _duckdb_database;

namespace xduckdb::task {

// 分组聚合执行器。它拥有聚合状态和必要的 DuckDB 临时资源，不保存输入页中的字符串视图。
class GroupedAggregation {
public:
    // 根据已绑定的分组聚合计划创建本地聚合状态；database 用于需要共享 DuckDB 资源的路径。
    explicit GroupedAggregation(const plan::GroupedAggregationPlan& plan, _duckdb_database* database = nullptr,
                               QueryMemoryLimit memory_limit = {});
    // 释放聚合状态和可能创建的 DuckDB 临时表；调用方必须先消费完最后一个 next() 批次，
    // 且不能仍有引用 ProjectedRows 中变长视图的调用栈。
    ~GroupedAggregation();
    // 加入一个输入批次，列布局必须匹配计划中的输入通道。返回后即可释放或复用 rows，
    // 实现会复制聚合所需值，不保存其中的 string_view。
    void add(const iceberg::ProjectedRows& rows);
    // 加入聚合节点上的常量行，例如无分组键或常量投影。
    void add_constants(const std::vector<std::vector<plan::ExpressionConstant>>& rows);
    // 合并一个 Trino Page 中的 PARTIAL 聚合状态；page 只在调用期间有效，实现解析后保留自有状态。
    void merge(std::string_view page);
    // 产出一批聚合结果。返回行中的 VARCHAR 视图引用内部批次或 DuckDB chunk，
    // 有效到下一次 next() 或销毁对象；调用方必须在此之前编码或复制。
    // byte_limit 限制输出批次的逻辑载荷，用于对齐 HTTP 响应大小。
    std::optional<iceberg::ProjectedRows> next(std::size_t byte_limit);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
