#pragma once

#include "engine/decimal.hpp"
#include "plan/expression/model.hpp"

namespace xduckdb::engine {

using ExpressionValue = std::variant<std::monostate, protocol::Int128, std::string_view>;

// 对已绑定的列通道逐行求值。NULL 返回 monostate；字符串视图可能引用输入页或表达式常量，
// 调用方必须在源页和表达式对象存活期间消费。
//
// 求值器不复制 VARCHAR 载荷，也不做 Trino 隐式类型转换。调用前必须确认
// ScalarExpression 的 Op、参数数量和 BlockType 已由计划绑定层校验；运行期只处理
// NULL 三值逻辑、定点数值和当前行的物理表示。非法表达式或越界通道属于编程/合同
// 错误，由 Task 失败边界记录，不能静默返回空值。
ExpressionValue evaluate_expression(const plan::ScalarExpression& expression,
                                    const protocol::ProjectionPage& columns, std::size_t row);

// 返回整数表示的数值。日期使用 epoch days，DECIMAL 使用未缩放整数，NULL 返回 nullopt。
std::optional<protocol::Int128> evaluate_numeric(const plan::ScalarExpression& expression,
                                               const protocol::ProjectionPage& columns, std::size_t row);

// 按可下推列域与 residual 表达式共同筛选行。SQL 三值逻辑中的 FALSE 和 UNKNOWN 都不保留。
bool matches_scan(const std::optional<plan::ScalarExpression>& filter,
                  const std::vector<plan::ScanDomain>& constraints,
                  const protocol::ProjectionPage& columns, std::size_t row);
using decimal::narrow_numeric;

}
