#pragma once

#include "plan/fragment.hpp"
#include "plan/types.hpp"
#include "protocol/json_fields.hpp"
#include "protocol/task_update.hpp"

#include <algorithm>
#include <array>
#include <memory>

namespace xduckdb::plan::detail {

using namespace duckdb_yyjson;
using namespace protocol::json;
using protocol::max_bigint_channels;
using protocol::max_output_partitions;

struct ScanSymbol {
    std::string_view name;
    std::string_view type;
    bool operator==(const ScanSymbol& other) const { return name == other.name && type == other.type; }
};


struct ProjectionScope {
    yyjson_val* assignments;
    const ProjectionScope* source;
};

ScalarExpression decode_expression(yyjson_val* node, std::string_view type,
                                   const std::vector<ScanSymbol>& inputs, unsigned depth = 0,
                                   const ProjectionScope* scope = nullptr);

struct SymbolComparison {
    ScanSymbol left;
    ScanSymbol right;
    iceberg::Comparison operation;
};

struct LikeFilter {
    ScanSymbol column;
    std::string pattern;
    std::optional<std::string> escape;
    bool negated;
};

inline constexpr std::string_view decimal_sum_id = "sum(decimal(p,s)):decimal(38,s)";
inline constexpr std::string_view decimal_avg_id = "avg(decimal(p,s)):decimal(p,s)";

struct AggregateCall {
    GroupedAggregationPlan::Aggregate::Kind kind;
    std::string_view input_type;
    std::string_view result_type;
    yyjson_val* argument;
};

ScanSymbol read_symbol(yyjson_val* node);
std::string symbol_key(ScanSymbol symbol);
std::vector<ScanSymbol> scan_symbols(yyjson_val* object, const char* key, bool allow_empty = false);
std::size_t numeric_channel(const std::vector<ScanSymbol>& inputs, ScanSymbol reference);
std::string_view bigint_symbol(yyjson_val* value);
std::vector<std::string_view> bigint_symbols(yyjson_val* object, const char* key);
std::size_t channel_of(const std::vector<std::string_view>& layout, std::string_view symbol);

std::vector<std::uint32_t> output_buckets(yyjson_val* scheme);
std::vector<std::size_t> hash_channels(yyjson_val* partitioning, const std::vector<ScanSymbol>& layout);
std::vector<SortKey> sort_keys(yyjson_val* node, const std::vector<ScanSymbol>& layout);
std::optional<RemoteProjectionPlan> remote_projection(yyjson_val*& node, const std::vector<ScanSymbol>& layout);
BigintScanPlan decode_top_n(yyjson_val* root, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            std::string_view catalog_id);

std::string_view expression_type(yyjson_val* node, unsigned depth = 0);
ScalarExpression decode_scalar_call(yyjson_val* node, std::string_view type,
                                    const std::vector<ScanSymbol>& inputs, unsigned depth,
                                    const ProjectionScope* scope);
std::optional<SymbolComparison> scan_column_comparison(yyjson_val* predicate);
std::optional<LikeFilter> like_filter(yyjson_val* node);
AggregateCall aggregate_call(yyjson_val* entry, bool partial);
std::string_view aggregate_output_type(const AggregateCall& call, bool partial);

std::vector<ProjectionBinding> bind_projection(yyjson_val* assignments, const std::vector<ScanSymbol>& outputs,
                                               const std::vector<ScanSymbol>& inputs,
                                               std::optional<ScanSymbol> unique = {}, const ProjectionScope* scope = nullptr);
yyjson_val* read_only_iceberg_handle(yyjson_val* scan, std::string_view catalog_id);
ScanDomain decode_scan_domain(yyjson_val* item, const std::vector<iceberg::ColumnProjection>& columns,
                              const std::vector<ScanSymbol>& inputs);
std::vector<ScanSymbol> bind_aggregate_scan(BigintScanPlan& plan, yyjson_val* root, yyjson_val* scan,
                                           std::string_view catalog_id);
BigintScanPlan bind_scan(BigintScanPlan plan, yyjson_val* root, yyjson_val* scan,
                         const std::vector<ScanSymbol>& layout, const std::vector<std::string_view>& output,
                         std::string_view catalog_id);

std::vector<ScanSymbol> join_outputs(yyjson_val* join);
std::vector<ScanSymbol> join_exchange_layout(yyjson_val* node, const std::vector<ScanSymbol>& join_keys,
                                           bool distinct = false);
void bind_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* join,
               const std::vector<ScanSymbol>& outputs, std::string_view catalog_id, unsigned depth = 0,
               yyjson_val* residual = nullptr);
std::vector<ScanSymbol> bind_null_aware_anti_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* node,
                                                 yyjson_val* predicate, std::string_view catalog_id);

std::vector<ScanSymbol> aggregate_outputs(yyjson_val* node, bool partial);
std::optional<BigintScanPlan> decode_grouped_aggregation(yyjson_val* root, yyjson_val* node,
                                                        const std::vector<ScanSymbol>& outputs, std::string_view catalog_id,
                                                        bool allow_nested = true, bool scan_only = false,
                                                        bool force_grouped = false);
std::optional<BigintScanPlan> decode_decimal_sum(yyjson_val* root, yyjson_val* node, ScanSymbol output,
                                                std::string_view catalog_id);
std::optional<BigintScanPlan> bind_bigint_aggregation(yyjson_val* root, yyjson_val*& scan,
                                                     std::vector<std::string_view>& output,
                                                     BigintScanPlan::Operation& operation,
                                                     const std::vector<std::uint32_t>& buckets,
                                                     std::size_t hash_channel, bool typed_projection);

}
