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
// depth 用于限制递归深度，避免畸形 JSON 触发栈溢出。
std::string_view expression_type(yyjson_val* node, unsigned depth = 0);

// 校验声明类型和递归深度，将列引用绑定到输入通道，并复制常量。
// scope 表示连续 Project 中可引用的上游赋值链；返回的表达式拥有常量副本，
// 但其中类型名称和 JSON 派生字符串仍由 Fragment 文档或已绑定生命周期保证。
ScalarExpression decode_expression(yyjson_val* node, std::string_view type,
                                   const std::vector<ScanSymbol>& inputs, unsigned depth = 0,
                                   const ProjectionScope* scope = nullptr);

// 按下游输出列顺序绑定表达式。unique 对应由 Task 生成的通道。
// assignments 为空时返回输入直通投影；任一表达式类型或符号无法绑定即抛错。
std::vector<ProjectionBinding> bind_projection(yyjson_val* assignments, const std::vector<ScanSymbol>& outputs,
                                               const std::vector<ScanSymbol>& inputs,
                                               std::optional<ScanSymbol> unique = {}, const ProjectionScope* scope = nullptr);

}
