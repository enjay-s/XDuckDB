#include "plan/parser_internal.hpp"

namespace xduckdb::plan::detail {

using protocol::BooleanColumn;
using protocol::decode_numeric_block;
using protocol::decode_variable_block;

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
        if (type != "boolean" && type != "varbinary") {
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
        } else if (type == "boolean") {
            const auto column = decode_numeric_block(block, 1);
            const auto* values = std::get_if<BooleanColumn>(&column);
            if (!values) {
                throw std::invalid_argument("Invalid Trino BOOLEAN constant");
            }
            if (values->front()) {
                result.constant = Int128{0, static_cast<std::uint64_t>(*values->front())};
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
