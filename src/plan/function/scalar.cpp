// Trino 标量函数签名校验和可下推 LIKE 模式解码。
// LIKE pattern 的自定义二进制编码必须完整校验长度、转义位置和字符范围。

#include "plan/function/scalar.hpp"

#include "plan/expression/parser.hpp"
#include "plan/operator/binary.hpp"
#include "plan/type/mapping.hpp"

namespace xduckdb::plan::detail {

using namespace duckdb_yyjson;
using namespace protocol::json;
using protocol::decode_variable_block;

namespace {

// 解码 Trino LikePattern Block，返回文本和可选的单字节转义字符。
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

// 识别直接作用于 VARCHAR 列的 LIKE/NOT LIKE，并把编译期模式保存为本地过滤条件。
// 返回 nullopt 表示该调用不是可下推的列 LIKE，调用方仍可走通用标量绑定；签名损坏或模式编码非法时抛错。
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

// 绑定白名单标量调用；二元运算最终委托 operator/binary 精确校验签名。
// 本函数只接受当前执行层有对应 Op 的内置函数；未登记函数、参数数量、类型或签名不一致均拒绝，
// 避免把 DuckDB 恰好存在但 Trino 语义未验证的函数误判为兼容。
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
    if (type == "bigint" && (function_name == "least" || function_name == "greatest") &&
        id == std::string(function_name) + "<e:orderable>(e):e") {
        const auto count = yyjson_arr_size(args);
        if (count == 0 || count > 32 || yyjson_arr_size(types) != count) {
            throw std::invalid_argument("Unsupported Trino BIGINT least or greatest arity");
        }
        ScalarExpression result{function_name == "least" ? Op::least : Op::greatest};
        for (std::size_t index = 0; index < count; ++index) {
            if (!yyjson_equals_str(yyjson_arr_get(types, index), "bigint")) {
                throw std::invalid_argument("Unsupported Trino BIGINT least or greatest argument type");
            }
            result.arguments.push_back(decode_child(yyjson_arr_get(args, index), "bigint"));
        }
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
    if (function_name == "$divide_round_to_scale" &&
        id == "$divide_round_to_scale(decimal(p,s),bigint):decimal(p,s)" &&
        left == type && right == "bigint" && scan_type(type).type == iceberg::ColumnType::decimal) {
        ScalarExpression result{Op::divide_round};
        result.precision = scan_type(type).precision;
        result.arguments.push_back(decode_child(yyjson_arr_get(args, 0), left));
        result.arguments.push_back(decode_child(yyjson_arr_get(args, 1), right));
        return result;
    }
    auto result = bind_binary_operator(function_name, id, type, left, right);
    result.arguments.push_back(decode_child(yyjson_arr_get(args, 0), left));
    result.arguments.push_back(decode_child(yyjson_arr_get(args, 1), right));
    return result;
}

}
