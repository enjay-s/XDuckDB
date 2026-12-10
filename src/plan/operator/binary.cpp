// Trino $operator$ 二元签名绑定，重点校验函数 ID、参数类型和 DECIMAL 精度公式。
// 本文件返回内部表达式，不执行运算；执行语义由 expression evaluator 或 DuckDB SQL 负责。

#include "plan/operator/binary.hpp"

#include "plan/type/mapping.hpp"

#include <algorithm>

namespace xduckdb::plan::detail {

using namespace duckdb_yyjson;
using namespace protocol::json;

namespace {

constexpr std::string_view equal_id = "$operator$equal<t:comparable>(t,t):boolean";
constexpr std::string_view less_id = "$operator$less_than<t:orderable>(t,t):boolean";
constexpr std::string_view less_equal_id = "$operator$less_than_or_equal<t:orderable>(t,t):boolean";

}

// 按 Trino 484 精确函数 ID 绑定二元运算，并计算 DECIMAL 结果精度、刻度和缩放位移。
// functionId 是最终兼容边界，不能只凭函数名判断；精度公式必须复算结果声明，防止溢出或缩放语义偏离 Trino。
ScalarExpression bind_binary_operator(std::string_view function_name, std::string_view id, std::string_view type,
                                      std::string_view left, std::string_view right)
{
    using Op = ScalarExpression::Op;
    using iceberg::ColumnType;

    ScalarExpression result{Op::equal};
    if (type == "boolean" && left == right && function_name == "$operator$equal" && id == equal_id) {
        result.operation = Op::equal;
    } else if (type == "boolean" && left == right && function_name == "$operator$less_than" && id == less_id) {
        result.operation = Op::less;
    } else if (type == "boolean" && left == right && function_name == "$operator$less_than_or_equal" &&
               id == less_equal_id) {
        result.operation = Op::less_equal;
    } else if (type == "bigint" && left == "bigint" && right == "bigint" &&
               function_name == "$operator$subtract" && id == "$operator$subtract(bigint,bigint):bigint") {
        result.operation = Op::subtract_bigint;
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
    return result;
}

// 识别可下推到 Parquet 扫描的 BIGINT/DATE 两列比较；非下推形态返回 nullopt 交通用表达式处理。
// 这里只做识别和符号复制，不读取数据；常量比较、复杂表达式和不支持类型必须保留给通用执行路径。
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
    if (id == less_id) {
        operation = iceberg::Comparison::less;
        name = "$operator$less_than";
    } else if (id == less_equal_id) {
        operation = iceberg::Comparison::less_equal;
        name = "$operator$less_than_or_equal";
    } else if (id != equal_id) {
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

}
