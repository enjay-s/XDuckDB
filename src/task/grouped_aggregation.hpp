#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"

struct _duckdb_database;

namespace xduckdb::task {

class GroupedAggregation {
public:
    explicit GroupedAggregation(const plan::GroupedAggregationPlan& plan, _duckdb_database* database = nullptr);
    ~GroupedAggregation();
    void add(const iceberg::ProjectedRows& rows);
    void add_constants(const std::vector<std::vector<plan::ExpressionConstant>>& rows);
    void merge(std::string_view page);
    // 变长视图有效到下一次 next() 或销毁对象。
    std::optional<iceberg::ProjectedRows> next(std::size_t byte_limit);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
