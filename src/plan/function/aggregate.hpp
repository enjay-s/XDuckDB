#pragma once

#include "plan/fragment.hpp"
#include "protocol/json_fields.hpp"

namespace xduckdb::plan::detail {

using protocol::json::yyjson_val;

inline constexpr std::string_view decimal_sum_id = "sum(decimal(p,s)):decimal(38,s)";
inline constexpr std::string_view decimal_avg_id = "avg(decimal(p,s)):decimal(p,s)";

struct AggregateCall {
    GroupedAggregationPlan::Aggregate::Kind kind;
    std::string_view input_type;
    std::string_view result_type;
    yyjson_val* argument;
};

// 参数和类型视图引用 Fragment。partial 区分原始参数和下游合并的状态列。
// 调用前应确认 entry 是 AggregationFunction 的 functionCall；不支持的函数 ID、
// 参数个数或签名会抛出解码错误。
AggregateCall aggregate_call(yyjson_val* entry, bool partial);

// DECIMAL SUM/AVG 在 PARTIAL 阶段输出 Trino VARBINARY 状态。
// FINAL 阶段返回实际 DECIMAL 结果类型；其他函数按原始结果类型处理。
std::string_view aggregate_output_type(const AggregateCall& call, bool partial);

}
