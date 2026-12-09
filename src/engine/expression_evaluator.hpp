#pragma once

#include "engine/decimal.hpp"
#include "plan/expression/model.hpp"

namespace xduckdb::engine {

using ExpressionValue = std::variant<std::monostate, protocol::Int128, std::string_view>;

// 对已绑定的列通道求值。NULL 返回 monostate，字符串可能引用输入列或表达式中的常量。
// 调用方在两者仍存活时消费字符串视图。
ExpressionValue evaluate_expression(const plan::ScalarExpression& expression,
                                    const protocol::ProjectionPage& columns, std::size_t row);

// 返回整数表示的数值。日期使用 epoch days，DECIMAL 使用未缩放整数，NULL 返回空值。
std::optional<protocol::Int128> evaluate_numeric(const plan::ScalarExpression& expression,
                                               const protocol::ProjectionPage& columns, std::size_t row);

// 按列域与 residual 共同筛选行。SQL 谓词的 FALSE 和 UNKNOWN 都不保留该行。
bool matches_scan(const std::optional<plan::ScalarExpression>& filter,
                  const std::vector<plan::ScanDomain>& constraints,
                  const protocol::ProjectionPage& columns, std::size_t row);
using decimal::narrow_numeric;

}
