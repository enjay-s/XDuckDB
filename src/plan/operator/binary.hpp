#pragma once

#include "iceberg/projection.hpp"
#include "plan/expression/model.hpp"
#include "plan/symbols.hpp"

namespace xduckdb::plan::detail {

struct SymbolComparison {
    ScanSymbol left;
    ScanSymbol right;
    iceberg::Comparison operation;
};

// 检查二元运算符的 Trino 484 标识和逻辑类型，返回含精度及缩放参数的表达式。
// 调用方校验内置标量身份和参数个数，并递归绑定左右参数。
ScalarExpression bind_binary_operator(std::string_view function_name, std::string_view id, std::string_view type,
                                      std::string_view left, std::string_view right);

// 识别扫描路径可直接消费的两列比较。返回的 symbol 引用当前 Fragment JSON。
std::optional<SymbolComparison> scan_column_comparison(yyjson_val* predicate);

}
