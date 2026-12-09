#pragma once

#include "plan/fragment.hpp"
#include "plan/symbols.hpp"

namespace xduckdb::plan::detail {

// 连续 Project 的赋值链在 Fragment 绑定期间有效。
struct ProjectionScope {
    yyjson_val* assignments;
    const ProjectionScope* source;
};

// 返回逻辑类型视图，调用方须在 Fragment 的 JSON 销毁前消费。
std::string_view expression_type(yyjson_val* node, unsigned depth = 0);

// 校验声明类型和递归深度，将列引用绑定到输入通道，并复制常量。
ScalarExpression decode_expression(yyjson_val* node, std::string_view type,
                                   const std::vector<ScanSymbol>& inputs, unsigned depth = 0,
                                   const ProjectionScope* scope = nullptr);

// 按下游输出列顺序绑定表达式。unique 对应由 Task 生成的通道。
std::vector<ProjectionBinding> bind_projection(yyjson_val* assignments, const std::vector<ScanSymbol>& outputs,
                                               const std::vector<ScanSymbol>& inputs,
                                               std::optional<ScanSymbol> unique = {}, const ProjectionScope* scope = nullptr);

}
