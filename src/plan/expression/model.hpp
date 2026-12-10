#pragma once

#include "protocol/bigint_page.hpp"

namespace xduckdb::plan {

using protocol::Int128;

using ExpressionConstant = std::variant<std::monostate, Int128, std::string>;

// 日期为 epoch days，DECIMAL 为未缩放整数。模型持有常量副本，channel 只引用执行时批次中的输入位置。
// 该模型是 Fragment 绑定后的长期计划，不得保存 yyjson_val、string_view 或 HTTP body 指针。
struct ScalarExpression {
    enum class Op { input, constant, equal, less, less_equal, multiply, conjunction, disjunction,
                    negate, is_null, in, searched_case, add, subtract, cast, divide_round, year, like, divide_decimal,
                    coalesce, substring, least, greatest, subtract_bigint };
    Op operation;
    std::size_t channel = 0;
    ExpressionConstant constant;
    std::uint8_t precision = 0;
    std::vector<ScalarExpression> arguments;
    std::uint8_t left_shift = 0;
    std::uint8_t right_shift = 0;
    std::optional<char> escape;
    std::uint8_t reduce_scale = 0;
};

struct ScanRange {
    // 扫描域中的一个连续区间；include_* 保留边界开闭语义。
    // lower/upper 已复制常量；任一为空表示该方向不受限，不能按 NULL 区间处理。
    ExpressionConstant lower;
    ExpressionConstant upper;
    bool include_lower;
    bool include_upper;
    // 常量已在绑定层复制；空下界或上界表示该方向无约束，调用方不得把它解释成 NULL。
};

struct ScanDomain {
    // 单个扫描通道的可下推值域和 NULL 允许状态；多个 range 之间按 OR 合并。
    std::size_t channel;
    bool null_allowed;
    std::vector<ScanRange> ranges;
};

}
