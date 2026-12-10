#pragma once

#include "plan/fragment.hpp"
#include "plan/symbols.hpp"

namespace xduckdb::plan::detail {

// 连续 Project 的赋值链在 Fragment 绑定期间有效。
struct ProjectionScope {
    // assignments 指向当前 Fragment JSON 中的赋值数组，不拥有 yyjson 文档。
    yyjson_val* assignments;
    // source 指向上游 Project 的作用域；指针链只在本次绑定调用及其 Fragment 文档存活期内有效。
    const ProjectionScope* source;
};

// 返回逻辑类型视图，调用方须在 Fragment 的 JSON 销毁前消费。
// depth 用于限制递归深度，避免畸形 JSON 触发栈溢出。
std::string_view expression_type(yyjson_val* node, unsigned depth = 0);

// 校验声明类型和递归深度，将列引用绑定到输入通道，并复制常量。
// scope 表示连续 Project 中可引用的上游赋值链，只在当前绑定调用内有效。
// 返回的 ScalarExpression 只持有自有常量和长期标量值，不保存 type 或 JSON 派生 string_view；
// 传入的 type 仅用于本次签名校验。
ScalarExpression decode_expression(yyjson_val* node, std::string_view type,
                                   const std::vector<ScanSymbol>& inputs, unsigned depth = 0,
                                   const ProjectionScope* scope = nullptr);

// 按下游输出列顺序绑定表达式。unique 对应由 Task 生成的通道。
// assignments 为空时返回输入直通投影；任一表达式类型或符号无法绑定即抛错。
std::vector<ProjectionBinding> bind_projection(yyjson_val* assignments, const std::vector<ScanSymbol>& outputs,
                                               const std::vector<ScanSymbol>& inputs,
                                               std::optional<ScanSymbol> unique = {}, const ProjectionScope* scope = nullptr);

}
