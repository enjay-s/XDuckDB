#pragma once

#include "iceberg/projection.hpp"
#include "plan/expression/model.hpp"
#include "plan/symbols.hpp"

namespace xduckdb::plan::detail {

// 两个扫描符号之间的可下推比较，供扫描域构造和残留表达式复用。
struct SymbolComparison {
    ScanSymbol left;
    ScanSymbol right;
    iceberg::Comparison operation;
};

// 检查二元运算符的 Trino 484 标识和逻辑类型，返回含精度及缩放参数的表达式。
// 调用方校验内置标量身份和参数个数，并递归绑定左右参数。
// function_name 是 Trino 函数名，id 是完整 functionId/signature，type 是声明结果类型。
// 类型组合不合法或 DECIMAL 精度无法表示时抛错，不返回可能溢出的隐式类型。
ScalarExpression bind_binary_operator(std::string_view function_name, std::string_view id, std::string_view type,
                                      std::string_view left, std::string_view right);

// 识别扫描路径可直接消费的两列比较。返回的 symbol 引用当前 Fragment JSON。
// 仅当两侧均为扫描符号、操作符受 Parquet 域过滤支持且类型可比较时返回；
// 常量、表达式或不支持类型返回 nullopt，由通用表达式执行器处理。
std::optional<SymbolComparison> scan_column_comparison(yyjson_val* predicate);

}
