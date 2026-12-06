#pragma once

#include "engine/query_pipeline.hpp"
#include "iceberg/parquet_query.hpp"
#include "plan/fragment.hpp"

#include <functional>
#include <string_view>

namespace xduckdb::task {

void register_scan_aggregation_functions(duckdb_connection connection);

struct UnscaledSql {
    std::string sql;
    unsigned precision;
};

using UnscaledInput = std::function<std::optional<UnscaledSql>(const plan::ScalarExpression&)>;
std::optional<UnscaledSql> bind_unscaled_sql(const plan::ScalarExpression& expression, const UnscaledInput& input);
std::optional<std::string> bind_partial_scan_input(const plan::GroupedAggregationPlan& group,
    const std::vector<iceberg::ColumnProjection>& columns, const std::vector<protocol::BlockType>& output,
    std::string_view relation);

struct ScanAggregationPlan {
    iceberg::ParquetQuery query;
    std::vector<protocol::BlockType> output;

    static std::optional<ScanAggregationPlan> bind(const plan::BigintScanPlan& plan);
};

class ScanAggregationPipeline {
public:
    using Status = engine::QueryPipeline::Status;

    ScanAggregationPipeline(duckdb_connection connection, const iceberg::Split& split,
                            const plan::BigintScanPlan& input, const plan::PartitionValues& partitions,
                            const ScanAggregationPlan& plan);
    ScanAggregationPipeline(const ScanAggregationPipeline&) = delete;
    ScanAggregationPipeline& operator=(const ScanAggregationPipeline&) = delete;

    Status step();
    bool submitted() const { return pipeline_.has_value(); }
    iceberg::ProjectedRows output() const;

private:
    const ScanAggregationPlan& plan_;
    std::optional<engine::QueryPipeline> pipeline_;
};

}
