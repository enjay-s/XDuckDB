// Trino 表达式 JSON 到内部 ScalarExpression 的递归绑定。
// 深度和分支数量有上限；所有子表达式都按声明类型校验，避免执行期才发现类型不一致。

#include "plan/expression/parser.hpp"

#include "plan/function/scalar.hpp"
#include "plan/type/mapping.hpp"

#include <algorithm>

namespace xduckdb::plan::detail {

using namespace duckdb_yyjson;
using namespace protocol::json;
using protocol::decode_variable_block;

// 读取表达式静态返回类型；CASE/COALESCE 从分支推导，逻辑表达式固定为 BOOLEAN。
// 返回的 string_view 可能指向 Fragment JSON 或调用方传入的类型字符串，调用方不得跨 JSON 文档释放使用。
std::string_view expression_type(yyjson_val* node, unsigned depth)
{
    if (depth >= 12) {
        throw std::invalid_argument("Trino expression exceeds the depth limit");
    }
    const auto tag = string_field(node, "@type");
    if (tag == "call") {
        return string_field(property(property(node, "function"), "signature"), "returnType");
    }
    if (tag == "case") {
        return expression_type(property(node, "defaultValue"), depth + 1);
    }
    if (tag == "coalesce") {
        return expression_type(yyjson_arr_get_first(array_field(node, "operands")), depth + 1);
    }
    if (tag == "in" || tag == "logical" || tag == "isnull") {
        return "boolean";
    }
    return string_field(node, "type");
}

// 递归解码一个表达式节点，并把 reference 绑定到当前输入符号布局或投影作用域。
// 成功时返回自有常量和子表达式的 ScalarExpression；类型名称、函数 ID 等视图仍借用当前 Fragment 文档。
// 深度、分支数量或声明类型不一致时抛出 invalid_argument，由上层统一归类为计划不支持或请求合同错误。
ScalarExpression decode_expression(yyjson_val* node, std::string_view type,
                                   const std::vector<ScanSymbol>& inputs, unsigned depth, const ProjectionScope* scope)
{
    using Op = ScalarExpression::Op;
    if (depth >= 12 || expression_type(node) != type) {
        throw std::invalid_argument("Trino expression exceeds the depth limit or differs from its declared type");
    }
    const auto decode_child = [&](yyjson_val* child, std::string_view child_type) {
        return decode_expression(child, child_type, inputs, depth + 1, scope);
    };
    const auto tag = string_field(node, "@type");
    if (tag == "cast") {
        // 当前只保留整数到 BIGINT 的直通，以及整数/BIGINT/DECIMAL 到 DECIMAL 的缩放转换。
        // 提高 scale 时使用 left_shift 放大；降低 scale 时使用 reduce_scale 收窄，执行器负责溢出检查。
        const auto input = property(node, "expression");
        const auto input_type = expression_type(input);
        const auto from = scan_type(input_type), to = scan_type(type);
        using iceberg::ColumnType;
        if (string_field(node, "kind") != "CONVERT") {
            throw std::invalid_argument("Unsupported Trino cast kind");
        }
        auto child = decode_child(input, input_type);
        if (from.type == ColumnType::integer && to.type == ColumnType::bigint) {
            return child;
        }
        if ((from.type != ColumnType::decimal && from.type != ColumnType::integer && from.type != ColumnType::bigint) ||
            to.type != ColumnType::decimal) {
            throw std::invalid_argument("Unsupported Trino cast types");
        }
        ScalarExpression result{Op::cast};
        result.precision = to.precision;
        result.left_shift = std::max(0, to.scale - from.scale);
        result.reduce_scale = std::max(0, from.scale - to.scale);
        result.arguments.push_back(std::move(child));
        return result;
    }
    if (tag == "reference" || tag == "constant") {
        // reference 在存在 ProjectionScope 时沿连续 Project 赋值链展开，source 防止循环作用域无限递归。
        if (type != "varbinary") {
            scan_type(type);
        }
        if (tag == "reference") {
            const auto symbol = read_symbol(node);
            if (scope) {
                return decode_expression(property(scope->assignments, symbol_key(symbol).c_str()), type, inputs,
                                         depth + 1, scope->source);
            }
            ScalarExpression result{Op::input, numeric_channel(inputs, symbol)};
            if (type.substr(0, 8) == "decimal(") {
                result.precision = scan_type(type).precision;
            }
            return result;
        }
        const auto block = string_field(node, "valueAsBlock");
        ScalarExpression result{Op::constant};
        if (type == "varchar" || type == "varbinary") {
            if (auto value = decode_variable_block(block)) {
                result.constant = std::move(*value);
            }
        } else if (auto value = numeric_value(numeric_block(type, block, 1), 0)) {
            result.constant = *value;
        }
        return result;
    }
    if (tag == "logical") {
        const auto operation = string_field(node, "operator");
        const auto terms = array_field(node, "terms");
        const auto count = yyjson_arr_size(terms);
        if ((operation != "AND" && operation != "OR") || count < 2 || count > 32) {
            throw std::invalid_argument("Unsupported Trino logical expression");
        }
        ScalarExpression result{operation == "AND" ? Op::conjunction : Op::disjunction};
        for (std::size_t index = 0; index < count; ++index) {
            result.arguments.push_back(decode_child(yyjson_arr_get(terms, index), "boolean"));
        }
        return result;
    }
    if (tag == "in" || tag == "isnull") {
        // IN 的值表达式和每个列表项必须具有相同声明类型；列表上限用于限制畸形计划的解码和执行规模。
        const auto value = property(node, "value");
        const auto value_type = expression_type(value);
        ScalarExpression result{tag == "in" ? Op::in : Op::is_null};
        result.arguments.push_back(decode_child(value, value_type));
        if (tag == "in") {
            const auto list = array_field(node, "valueList");
            const auto count = yyjson_arr_size(list);
            if (count == 0 || count > 256) {
                throw std::invalid_argument("Unsupported Trino IN operand count");
            }
            for (std::size_t index = 0; index < count; ++index) {
                result.arguments.push_back(decode_child(yyjson_arr_get(list, index), value_type));
            }
        }
        return result;
    }
    if (tag == "case") {
        const auto clauses = array_field(node, "whenClauses");
        const auto count = yyjson_arr_size(clauses);
        if (count == 0 || count > 32) {
            throw std::invalid_argument("Unsupported Trino CASE branch count");
        }
        ScalarExpression result{Op::searched_case};
        for (std::size_t index = 0; index < count; ++index) {
            const auto clause = yyjson_arr_get(clauses, index);
            result.arguments.push_back(decode_child(property(clause, "operand"), "boolean"));
            result.arguments.push_back(decode_child(property(clause, "result"), type));
        }
        result.arguments.push_back(decode_child(property(node, "defaultValue"), type));
        return result;
    }
    if (tag == "coalesce") {
        const auto operands = array_field(node, "operands");
        const auto count = yyjson_arr_size(operands);
        if (count < 2 || count > 32) {
            throw std::invalid_argument("Unsupported Trino COALESCE operand count");
        }
        ScalarExpression result{Op::coalesce};
        for (std::size_t index = 0; index < count; ++index) {
            result.arguments.push_back(decode_child(yyjson_arr_get(operands, index), type));
        }
        return result;
    }
    if (tag != "call") {
        throw std::invalid_argument("Unsupported Trino expression: " + std::string(tag));
    }
    return decode_scalar_call(node, type, inputs, depth, scope);
}

// 按输出布局批量绑定投影；unique 列由 AssignUniqueId 特殊处理，无 assignment 时视为直通输入列。
std::vector<ProjectionBinding> bind_projection(yyjson_val* assignments, const std::vector<ScanSymbol>& outputs,
                                                const std::vector<ScanSymbol>& inputs,
                                                std::optional<ScanSymbol> unique, const ProjectionScope* scope)
{
    std::vector<ProjectionBinding> bindings;
    for (const auto output : outputs) {
        const auto type = block_type(output.type);
        if (unique && output == *unique) {
            bindings.push_back({type, {}});
        } else if (assignments) {
            bindings.push_back({type, decode_expression(property(assignments, symbol_key(output).c_str()), output.type, inputs, 0, scope)});
        } else {
            bindings.push_back({type, ScalarExpression{ScalarExpression::Op::input, numeric_channel(inputs, output)}});
        }
    }
    return bindings;
}

}
