// Trino 聚合函数签名白名单和部分/最终阶段输出类型绑定。
// 当前只接受执行层已有专用实现或 DuckDB 聚合路径的函数，不做通用函数注册。

#include "plan/function/aggregate.hpp"

#include "plan/type/mapping.hpp"

namespace xduckdb::plan::detail {

using namespace duckdb_yyjson;
using namespace protocol::json;

// 校验聚合调用的 catalog、函数种类、参数数量、DISTINCT/FILTER/ORDER 限制，并映射到内部 Kind。
// partial 阶段允许出现聚合状态参数，FINAL 阶段只应接收一个状态列；当前不支持 mask、filter、ordering 和 distinct。
AggregateCall aggregate_call(yyjson_val* entry, bool partial)
{
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    const auto resolved = property(entry, "resolvedFunction");
    const auto signature = property(resolved, "signature");
    const auto id = string_field(resolved, "functionId");
    const auto name = property(signature, "name");
    const auto types = array_field(signature, "argumentTypes");
    const auto count = yyjson_arr_size(types);
    const auto args = array_field(entry, "arguments");
    if (string_field(resolved, "catalogHandle") != "system:normal:system" ||
        string_field(resolved, "functionKind") != "AGGREGATE" ||
        string_field(name, "catalogName") != "system" || string_field(name, "schemaName") != "builtin" ||
        count > 1 || yyjson_arr_size(args) != (partial ? count : 1) ||
        !yyjson_is_false(property(entry, "distinct")) || present(entry, "mask") ||
        present(entry, "filter") || present(entry, "orderingScheme")) {
        throw std::invalid_argument("Unsupported Trino aggregate call");
    }
    const auto argument = yyjson_arr_get_first(args);
    if (argument && string_field(argument, "@type") != "reference") {
        throw std::invalid_argument("Trino aggregate input must bind to a symbol");
    }
    const auto input = count == 1 ? value_string(yyjson_arr_get_first(types), "argumentTypes") : std::string_view{};
    const auto result = string_field(signature, "returnType");
    const auto function = string_field(name, "functionName");
    if (function == "count" && result == "bigint" &&
        ((count == 0 && id == "count():bigint") || (count == 1 && id == "count<t>(t):bigint"))) {
        return {Kind::count, input, result, argument};
    }
    if (function == "sum" && id == "sum(bigint):bigint" && input == "bigint" && result == "bigint") {
        return {Kind::sum_bigint, input, result, argument};
    }
    if (function == "bool_or" && id == "bool_or(boolean):boolean" && input == "boolean" && result == "boolean") {
        return {Kind::bool_or, input, result, argument};
    }
    if ((function == "min" || function == "max") && count == 1 && input == result &&
        id == std::string(function) + "<t:orderable>(t):t" && block_type(input) != BlockType::variable_width) {
        return {function == "min" ? Kind::min : Kind::max, input, result, argument};
    }
    if (count == 1 && ((function == "sum" && id == decimal_sum_id) || (function == "avg" && id == decimal_avg_id))) {
        const auto column = scan_type(input);
        const bool avg = function == "avg";
        const auto sum_type = "decimal(38," + std::to_string(column.scale) + ")";
        if (column.type == iceberg::ColumnType::decimal && (avg ? result == input : result == sum_type)) {
            return {avg ? Kind::avg_decimal : Kind::sum_decimal, input, result, argument};
        }
    }
    throw std::invalid_argument("Unsupported Trino grouped aggregate function");
}

// 返回聚合在指定阶段的物理类型；DECIMAL SUM/AVG 的部分状态以 VARBINARY 传递。
// 该视图只用于绑定期间的类型比较和计划构造，不得在 Fragment JSON 释放后继续持有。
std::string_view aggregate_output_type(const AggregateCall& call, bool partial)
{
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    return partial && (call.kind == Kind::sum_decimal || call.kind == Kind::avg_decimal)
        ? std::string_view("varbinary") : call.result_type;
}

}
