#include "plan/parser_internal.hpp"

namespace xduckdb::plan::detail {

using protocol::decode_variable_block;

namespace {

std::pair<std::string, std::optional<char>> decode_like_pattern(yyjson_val* pattern)
{
    if (string_field(pattern, "@type") != "constant" || string_field(pattern, "type") != "LikePattern") {
        throw std::invalid_argument("Trino LIKE requires a compiled pattern constant");
    }
    const auto bytes = decode_variable_block(string_field(pattern, "valueAsBlock"));
    if (!bytes || bytes->size() < 5 || bytes->size() > 4105) {
        throw std::invalid_argument("Invalid Trino LIKE pattern bytes");
    }
    const auto read_int = [&](std::size_t offset) {
        std::uint32_t number = 0;
        for (unsigned i = 0; i < 4; ++i) {
            number |= std::uint32_t(static_cast<unsigned char>((*bytes)[offset + i])) << (i * 8);
        }
        return number;
    };
    const auto length = read_int(0);
    if (length > bytes->size() - 5) throw std::invalid_argument("Truncated Trino LIKE pattern");
    const auto has_escape = (*bytes)[4 + length];
    if ((has_escape != 0 && has_escape != 1) || bytes->size() != length + (has_escape ? 9 : 5)) {
        throw std::invalid_argument("Invalid Trino LIKE escape encoding");
    }
    auto text = bytes->substr(4, length);
    std::optional<char> escape;
    if (has_escape) {
        const auto code = read_int(5 + length);
        if (code == 0 || code > 127) throw std::invalid_argument("Unsupported Trino LIKE escape character");
        escape = static_cast<char>(code);
        for (std::size_t index = 0; index < text.size(); ++index) {
            if (text[index] == *escape &&
                (++index == text.size() || (text[index] != '%' && text[index] != '_' && text[index] != *escape))) {
                throw std::invalid_argument("Invalid escape in a Trino LIKE pattern");
            }
        }
    }
    return {std::move(text), escape};
}

}

std::optional<SymbolComparison> scan_column_comparison(yyjson_val* predicate)
{
    if (string_field(predicate, "@type") != "call") {
        return std::nullopt;
    }
    const auto function = property(predicate, "function");
    const auto signature = property(function, "signature");
    const auto args = array_field(predicate, "arguments");
    const auto types = array_field(signature, "argumentTypes");
    if (string_field(function, "catalogHandle") != "system:normal:system" ||
        string_field(function, "functionKind") != "SCALAR" || string_field(signature, "returnType") != "boolean" ||
        yyjson_arr_size(args) != 2 || yyjson_arr_size(types) != 2) {
        return std::nullopt;
    }
    const auto type = value_string(yyjson_arr_get(types, 0), "argumentTypes");
    if ((type != "bigint" && type != "date") || value_string(yyjson_arr_get(types, 1), "argumentTypes") != type) {
        return std::nullopt;
    }
    const auto left = yyjson_arr_get(args, 0);
    const auto right = yyjson_arr_get(args, 1);
    if (string_field(left, "@type") != "reference" || string_field(right, "@type") != "reference") {
        return std::nullopt;
    }
    const auto left_symbol = read_symbol(left);
    const auto right_symbol = read_symbol(right);
    if (left_symbol.name.empty() || right_symbol.name.empty() || left_symbol.type != type || right_symbol.type != type) {
        throw std::invalid_argument("Trino comparison operands differ from the declared column types");
    }
    const auto id = string_field(function, "functionId");
    auto operation = iceberg::Comparison::equal;
    const char* name = "$operator$equal";
    if (id == "$operator$less_than<t:orderable>(t,t):boolean") {
        operation = iceberg::Comparison::less;
        name = "$operator$less_than";
    } else if (id == "$operator$less_than_or_equal<t:orderable>(t,t):boolean") {
        operation = iceberg::Comparison::less_equal;
        name = "$operator$less_than_or_equal";
    } else if (id != "$operator$equal<t:comparable>(t,t):boolean") {
        if (type == "bigint") throw std::invalid_argument("Unsupported Trino BIGINT comparison function");
        return std::nullopt;
    }
    if (type == "date") {
        const auto signature_name = property(signature, "name");
        if (string_field(signature_name, "catalogName") != "system" ||
            string_field(signature_name, "schemaName") != "builtin" ||
            string_field(signature_name, "functionName") != name) {
            throw std::invalid_argument("Unsupported Trino DATE comparison signature");
        }
    }
    return SymbolComparison{left_symbol, right_symbol, operation};
}

std::optional<LikeFilter> like_filter(yyjson_val* node)
{
    if (string_field(node, "@type") != "call") return std::nullopt;
    const auto builtin = [](yyjson_val* call, std::string_view function, std::string_view id) {
        const auto resolved = property(call, "function");
        const auto signature = property(resolved, "signature");
        return string_field(resolved, "catalogHandle") == "system:normal:system" &&
            string_field(resolved, "functionKind") == "SCALAR" && string_field(resolved, "functionId") == id &&
            string_field(signature, "returnType") == "boolean" &&
            string_field(property(signature, "name"), "functionName") == function;
    };
    const bool negated = builtin(node, "$not", "$not(boolean):boolean");
    if (negated) node = only_element(node, "arguments");
    if (string_field(node, "@type") != "call" || !builtin(node, "$like", "$like(varchar(x),likepattern):boolean")) {
        return std::nullopt;
    }
    const auto args = array_field(node, "arguments");
    if (yyjson_arr_size(args) != 2) throw std::invalid_argument("Invalid Trino LIKE argument count");
    const auto value = yyjson_arr_get(args, 0);
    if (string_field(value, "@type") != "reference" || string_field(value, "type") != "varchar") {
        return std::nullopt;
    }
    auto [pattern, escape] = decode_like_pattern(yyjson_arr_get(args, 1));
    return LikeFilter{read_symbol(value), std::move(pattern),
        escape ? std::optional<std::string>(std::string(1, *escape)) : std::nullopt, negated};
}

ScalarExpression decode_scalar_call(yyjson_val* node, std::string_view type,
                                    const std::vector<ScanSymbol>& inputs, unsigned depth,
                                    const ProjectionScope* scope)
{
    using Op = ScalarExpression::Op;
    const auto decode_child = [&](yyjson_val* child, std::string_view child_type) {
        return decode_expression(child, child_type, inputs, depth + 1, scope);
    };
    const auto function = property(node, "function");
    const auto signature = property(function, "signature");
    const auto args = array_field(node, "arguments");
    const auto types = array_field(signature, "argumentTypes");
    const auto name = property(signature, "name");
    if (string_field(function, "catalogHandle") != "system:normal:system" ||
        string_field(function, "functionKind") != "SCALAR" ||
        string_field(name, "catalogName") != "system" || string_field(name, "schemaName") != "builtin") {
        throw std::invalid_argument("Unsupported Trino scalar function signature");
    }
    const auto function_name = string_field(name, "functionName");
    const auto id = string_field(function, "functionId");
    if (type == "boolean" && function_name == "$not" && id == "$not(boolean):boolean" &&
        yyjson_arr_size(args) == 1 && yyjson_arr_size(types) == 1 &&
        yyjson_equals_str(yyjson_arr_get_first(types), "boolean")) {
        ScalarExpression result{Op::negate};
        result.arguments.push_back(decode_child(yyjson_arr_get_first(args), "boolean"));
        return result;
    }
    if (type == "bigint" && function_name == "year" && id == "year(date):bigint" &&
        yyjson_arr_size(args) == 1 && yyjson_arr_size(types) == 1 &&
        yyjson_equals_str(yyjson_arr_get_first(types), "date")) {
        ScalarExpression result{Op::year};
        result.arguments.push_back(decode_child(yyjson_arr_get_first(args), "date"));
        return result;
    }
    if (type == "varchar" && function_name == "substring" && id == "substring(varchar(x),bigint,bigint):varchar(x)" &&
        yyjson_arr_size(args) == 3 && yyjson_arr_size(types) == 3 &&
        yyjson_equals_str(yyjson_arr_get(types, 0), "varchar") &&
        yyjson_equals_str(yyjson_arr_get(types, 1), "bigint") &&
        yyjson_equals_str(yyjson_arr_get(types, 2), "bigint")) {
        ScalarExpression result{Op::substring};
        result.arguments.push_back(decode_child(yyjson_arr_get(args, 0), "varchar"));
        result.arguments.push_back(decode_child(yyjson_arr_get(args, 1), "bigint"));
        result.arguments.push_back(decode_child(yyjson_arr_get(args, 2), "bigint"));
        return result;
    }
    if (yyjson_arr_size(args) != 2 || yyjson_arr_size(types) != 2) {
        throw std::invalid_argument("Unsupported Trino scalar function arity");
    }
    const auto left = value_string(yyjson_arr_get(types, 0), "argumentTypes");
    const auto right = value_string(yyjson_arr_get(types, 1), "argumentTypes");
    if (type == "boolean" && left == "varchar" && right == "LikePattern" &&
        function_name == "$like" && id == "$like(varchar(x),likepattern):boolean") {
        auto [pattern, escape] = decode_like_pattern(yyjson_arr_get(args, 1));
        ScalarExpression result{Op::like, 0, std::move(pattern)};
        result.escape = escape;
        result.arguments.push_back(decode_child(yyjson_arr_get(args, 0), left));
        return result;
    }
    ScalarExpression result{Op::equal};
    if (type == "boolean" && left == right && function_name == "$operator$equal" &&
        id == "$operator$equal<t:comparable>(t,t):boolean") {
        result.operation = Op::equal;
    } else if (type == "boolean" && left == right && function_name == "$operator$less_than" &&
               id == "$operator$less_than<t:orderable>(t,t):boolean") {
        result.operation = Op::less;
    } else if (type == "boolean" && left == right && function_name == "$operator$less_than_or_equal" &&
               id == "$operator$less_than_or_equal<t:orderable>(t,t):boolean") {
        result.operation = Op::less_equal;
    } else if (function_name == "$divide_round_to_scale" &&
               id == "$divide_round_to_scale(decimal(p,s),bigint):decimal(p,s)" &&
               left == type && right == "bigint" && scan_type(type).type == iceberg::ColumnType::decimal) {
        result.operation = Op::divide_round;
        result.precision = scan_type(type).precision;
    } else if (function_name == "$operator$divide" &&
               id == "$operator$divide<r_precision:min((((a_precision - a_scale) + b_scale) + "
                     "max(6, ((a_scale + b_precision) + 1))), 38),r_scale:min(max(6, ((a_scale + b_precision) + 1)), "
                     "if(((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))) - "
                     "max(6, ((a_scale + b_precision) + 1))) > 32, 6, (38 - ((((a_precision - a_scale) + b_scale) + "
                     "max(6, ((a_scale + b_precision) + 1))) - max(6, ((a_scale + b_precision) + 1))))))>"
                     "(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)") {
        const auto a = scan_type(left), b = scan_type(right), out = scan_type(type);
        const int integral = a.precision - a.scale + b.scale;
        const int scale = std::max(6, a.scale + b.precision + 1);
        const int shift = out.scale - a.scale + b.scale;
        using iceberg::ColumnType;
        if (a.type != ColumnType::decimal || b.type != ColumnType::decimal || out.type != ColumnType::decimal ||
            out.precision != std::min(38, integral + scale) ||
            out.scale != std::min(scale, integral > 32 ? 6 : 38 - integral) || shift < 0) {
            throw std::invalid_argument("Unsupported Trino DECIMAL divide signature or scale");
        }
        result.operation = Op::divide_decimal;
        result.precision = out.precision;
        result.left_shift = static_cast<std::uint8_t>(shift);
    } else if ((function_name == "$operator$add" || function_name == "$operator$subtract") &&
               id == std::string(function_name) +
                   "<r_precision:min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38),"
                   "r_scale:min(max(a_scale, b_scale), (min(((max(a_scale, b_scale) + max((a_precision - a_scale), "
                   "(b_precision - b_scale))) + 1), 38) - max((a_precision - a_scale), (b_precision - b_scale))))>"
                   "(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)") {
        const auto a = scan_type(left), b = scan_type(right), out = scan_type(type);
        const auto scale = std::max(a.scale, b.scale);
        const auto integer = std::max(a.precision - a.scale, b.precision - b.scale);
        using iceberg::ColumnType;
        if (a.type != ColumnType::decimal || b.type != ColumnType::decimal || out.type != ColumnType::decimal ||
            out.scale != scale || out.precision != std::min(38, integer + scale + 1)) {
            throw std::invalid_argument("Unsupported Trino DECIMAL add or subtract with result rescaling");
        }
        result.operation = function_name == "$operator$add" ? Op::add : Op::subtract;
        result.precision = out.precision;
        result.left_shift = scale - a.scale;
        result.right_shift = scale - b.scale;
    } else if (function_name == "$operator$multiply" &&
               id == "$operator$multiply<r_precision:min((a_precision + b_precision), 38),"
                     "r_scale:min((a_scale + b_scale), if(((a_precision + b_precision) - "
                     "(a_scale + b_scale)) > 32, 6, (38 - ((a_precision + b_precision) - "
                     "(a_scale + b_scale)))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):"
                     "decimal(r_precision,r_scale)") {
        const auto a = scan_type(left), b = scan_type(right), out = scan_type(type);
        const int scale = a.scale + b.scale;
        const int integral = a.precision + b.precision - scale;
        using iceberg::ColumnType;
        if (a.type != ColumnType::decimal || b.type != ColumnType::decimal || out.type != ColumnType::decimal ||
            out.scale != std::min(scale, integral > 32 ? 6 : 38 - integral) ||
            out.precision != std::min(38, a.precision + b.precision)) {
            throw std::invalid_argument("Unsupported Trino DECIMAL multiply signature or scale");
        }
        result.operation = Op::multiply;
        result.precision = out.precision;
        const int shift = scale - out.scale;
        if (shift >= 38) {
            throw std::invalid_argument("Unsupported Trino DECIMAL multiply scale reduction");
        }
        result.reduce_scale = static_cast<std::uint8_t>(shift);
    } else {
        throw std::invalid_argument("Unsupported Trino numeric function");
    }
    result.arguments.push_back(decode_child(yyjson_arr_get(args, 0), left));
    result.arguments.push_back(decode_child(yyjson_arr_get(args, 1), right));
    return result;
}

AggregateCall aggregate_call(yyjson_val* entry, bool partial)
{
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    const auto resolved = property(entry, "resolvedFunction");
    const auto signature = property(resolved, "signature");
    const auto id = string_field(resolved, "functionId");
    const auto name = property(signature, "name");
    const auto types = array_field(signature, "argumentTypes");
    const auto count = yyjson_arr_size(types);
    const auto args = array_field(entry, "arguments");
    if (string_field(resolved, "catalogHandle") != "system:normal:system" ||
        string_field(resolved, "functionKind") != "AGGREGATE" ||
        string_field(name, "catalogName") != "system" || string_field(name, "schemaName") != "builtin" ||
        count > 1 || yyjson_arr_size(args) != (partial ? count : 1) ||
        !yyjson_is_false(property(entry, "distinct")) || present(entry, "mask") ||
        present(entry, "filter") || present(entry, "orderingScheme")) {
        throw std::invalid_argument("Unsupported Trino aggregate call");
    }
    const auto argument = yyjson_arr_get_first(args);
    if (argument && string_field(argument, "@type") != "reference") {
        throw std::invalid_argument("Trino aggregate input must bind to a symbol");
    }
    const auto input = count == 1 ? value_string(yyjson_arr_get_first(types), "argumentTypes") : std::string_view{};
    const auto result = string_field(signature, "returnType");
    const auto function = string_field(name, "functionName");
    if (function == "count" && result == "bigint" &&
        ((count == 0 && id == "count():bigint") || (count == 1 && id == "count<t>(t):bigint"))) {
        return {Kind::count, input, result, argument};
    }
    if (function == "sum" && id == "sum(bigint):bigint" && input == "bigint" && result == "bigint") {
        return {Kind::sum_bigint, input, result, argument};
    }
    if (function == "bool_or" && id == "bool_or(boolean):boolean" && input == "boolean" && result == "boolean") {
        return {Kind::bool_or, input, result, argument};
    }
    if ((function == "min" || function == "max") && count == 1 && input == result &&
        id == std::string(function) + "<t:orderable>(t):t" && block_type(input) != BlockType::variable_width) {
        return {function == "min" ? Kind::min : Kind::max, input, result, argument};
    }
    if (count == 1 && ((function == "sum" && id == decimal_sum_id) || (function == "avg" && id == decimal_avg_id))) {
        const auto column = scan_type(input);
        const bool avg = function == "avg";
        const auto sum_type = "decimal(38," + std::to_string(column.scale) + ")";
        if (column.type == iceberg::ColumnType::decimal && (avg ? result == input : result == sum_type)) {
            return {avg ? Kind::avg_decimal : Kind::sum_decimal, input, result, argument};
        }
    }
    throw std::invalid_argument("Unsupported Trino grouped aggregate function");
}

std::string_view aggregate_output_type(const AggregateCall& call, bool partial)
{
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    return partial && (call.kind == Kind::sum_decimal || call.kind == Kind::avg_decimal)
        ? std::string_view("varbinary") : call.result_type;
}

}
