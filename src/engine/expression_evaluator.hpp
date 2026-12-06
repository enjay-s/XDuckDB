#pragma once

#include "engine/decimal.hpp"
#include "plan/expression.hpp"

namespace xduckdb::engine {

using ExpressionValue = std::variant<std::monostate, protocol::Int128, std::string_view>;

ExpressionValue evaluate_expression(const plan::ScalarExpression& expression,
                                    const protocol::ProjectionPage& columns, std::size_t row);
std::optional<protocol::Int128> evaluate_numeric(const plan::ScalarExpression& expression,
                                               const protocol::ProjectionPage& columns, std::size_t row);
bool matches_scan(const std::optional<plan::ScalarExpression>& filter,
                  const std::vector<plan::ScanDomain>& constraints,
                  const protocol::ProjectionPage& columns, std::size_t row);
using decimal::narrow_numeric;

}
