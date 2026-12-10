#pragma once

#include "plan/fragment.hpp"
#include "protocol/json_fields.hpp"

namespace xduckdb::plan::detail {

using protocol::json::yyjson_val;

inline constexpr std::string_view decimal_sum_id = "sum(decimal(p,s)):decimal(38,s)";
inline constexpr std::string_view decimal_avg_id = "avg(decimal(p,s)):decimal(p,s)";

// 聚合调用的绑定中间态；字符串视图和 yyjson 指针只在 Fragment 绑定调用内有效。
struct AggregateCall {
    GroupedAggregationPlan::Aggregate::Kind kind;
    // input_type/result_type 是 Fragment JSON 中的类型名视图，只在 aggregate_call() 调用链内用于签名比较。
    std::string_view input_type;
    std::string_view result_type;
    // argument 指向 Fragment JSON 的聚合参数节点；调用方不得保存该指针到长期计划。
    yyjson_val* argument;
};

// 从 AggregationFunction 的 functionCall 中绑定聚合身份和参数类型。
// 返回结构中的 string_view 引用 yyjson/Fragment 文档，文档释放后不得继续使用。
// partial 区分原始参数和下游合并的状态列；调用前应确认 entry 的节点类型。
// 不支持的函数 ID、参数个数或签名会抛出解码错误，调用方按请求合同或 Fragment 能力缺口分类。
AggregateCall aggregate_call(yyjson_val* entry, bool partial);

// 返回聚合在指定阶段的 Trino 逻辑类型。DECIMAL SUM/AVG 在 PARTIAL 阶段输出
// Trino VARBINARY 状态；FINAL 阶段返回实际 DECIMAL 结果类型；其他函数按原始结果类型处理。
// 返回值是 Fragment 文档内的视图，只用于当前绑定过程中的类型比较和计划构造。
std::string_view aggregate_output_type(const AggregateCall& call, bool partial);

}
