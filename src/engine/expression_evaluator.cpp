// 本地表达式求值器，用于未下沉 DuckDB SQL 的 Filter、Project、CASE、LIKE 和函数路径。
// 字符串视图的所有权属于当前投影页或常量表达式，调用方不得跨批次持有。

#include "engine/expression_evaluator.hpp"

#include "duckdb.h"

#include <algorithm>
#include <stdexcept>

namespace xduckdb::engine {

namespace {

using protocol::Int128;
using protocol::ProjectionColumn;
using plan::ScalarExpression;
using namespace decimal;

// 表达式值的 monostate 表示 Trino NULL。
bool is_null(const ExpressionValue& value)
{
    return std::holds_alternative<std::monostate>(value);
}

// 将已绑定的常量模型转换为求值器可读取的标量值；字符串常量由表达式模型持有。
ExpressionValue from_constant(const plan::ExpressionConstant& value)
{
    if (const auto* text = std::get_if<std::string>(&value)) {
        return std::string_view(*text);
    }
    if (const auto* number = std::get_if<Int128>(&value)) {
        return *number;
    }
    return {};
}

// 按行读取一个投影列。调用方保证 row 不超过该列当前批次长度，字符串返回视图而非复制。
ExpressionValue read_value(const ProjectionColumn& column, std::size_t row)
{
    if (const auto* values = std::get_if<protocol::VarcharColumn>(&column)) {
        if (const auto value = values->at(row)) {
            return *value;
        }
    } else if (const auto value = protocol::numeric_value(column, row)) {
        return *value;
    }
    return {};
}

// 把三值逻辑中的 NULL 和非 true 值都视为假；调用方负责先执行 IS NULL 等显式谓词。
bool is_true(const ExpressionValue& value)
{
    return !is_null(value) && std::get<Int128>(value).low != 0;
}

// 比较两个已解码标量并返回 -1/0/1。DECIMAL 必须已经归一到相同精度语义，字符串按字节序比较。
int compare(const ExpressionValue& left, const ExpressionValue& right)
{
    if (const auto* text = std::get_if<std::string_view>(&left)) {
        return text->compare(std::get<std::string_view>(right));
    }
    const auto a = signed_value(std::get<Int128>(left));
    const auto b = signed_value(std::get<Int128>(right));
    return (a > b) - (a < b);
}

// 返回 UTF-8 文本中从当前字节位置前进一个字符的位置，跳过续字节。
std::size_t next_character(std::string_view text, std::size_t index)
{
    ++index;
    while (index < text.size() && (static_cast<unsigned char>(text[index]) & 0xc0) == 0x80) {
        ++index;
    }
    return index;
}

// 实现 Trino substring 的字符位置和长度语义，负起点从字符串末尾向前计数。
std::string_view substring(std::string_view text, std::int64_t start, std::int64_t length)
{
    if (start == 0 || length <= 0) {
        return {};
    }
    if (start < 0) {
        std::int64_t characters = 0;
        for (std::size_t offset = 0; offset < text.size(); offset = next_character(text, offset)) {
            ++characters;
        }
        if (start < -characters) {
            return {};
        }
        start += characters + 1;
    }
    std::size_t first = 0;
    while (start > 1 && first < text.size()) {
        first = next_character(text, first);
        --start;
    }
    auto end = first;
    while (length > 0 && end < text.size()) {
        end = next_character(text, end);
        --length;
    }
    return text.substr(first, end - first);
}

// 按 Trino LIKE 规则匹配文本；pattern 已完成编译和转义校验，escape 为空时不允许转义。
bool matches_like(std::string_view value, std::string_view pattern, std::optional<char> escape)
{
    std::size_t input = 0, token = 0;
    std::size_t wildcard_input = 0, wildcard_tail = std::string_view::npos;
    while (input < value.size()) {
        if (token < pattern.size()) {
            const bool escaped = escape && pattern[token] == *escape;
            const auto literal = token + escaped;
            const auto kind = pattern[literal];
            if (!escaped && kind == '%') {
                wildcard_tail = ++token;
                wildcard_input = input;
                continue;
            }
            const auto end = next_character(value, input);
            const auto literal_end = next_character(pattern, literal);
            if ((!escaped && kind == '_') || value.substr(input, end - input) == pattern.substr(literal, literal_end - literal)) {
                input = end;
                token = literal_end;
                continue;
            }
        }
        if (wildcard_tail == std::string_view::npos) {
            return false;
        }
        wildcard_input = next_character(value, wildcard_input);
        input = wildcard_input;
        token = wildcard_tail;
    }
    while (token < pattern.size() && pattern[token] == '%' && (!escape || *escape != '%')) {
        ++token;
    }
    return token == pattern.size();
}

}

// 递归求值已绑定表达式。函数假设 arguments 已由计划层完成签名和通道校验。
ExpressionValue evaluate_expression(const ScalarExpression& expression, const protocol::ProjectionPage& columns,
                                    std::size_t row)
{
    using Op = ScalarExpression::Op;
    const auto& arguments = expression.arguments;
    const auto evaluate = [&](const auto& argument) { return evaluate_expression(argument, columns, row); };
    switch (expression.operation) {
        case Op::input: return read_value(columns.at(expression.channel), row);
        case Op::constant: return from_constant(expression.constant);
        case Op::least:
        case Op::greatest: {
            auto result = evaluate(arguments.front());
            bool saw_null = is_null(result);
            for (auto argument = arguments.begin() + 1; argument != arguments.end(); ++argument) {
                const auto candidate = evaluate(*argument);
                saw_null |= is_null(candidate);
                // Trino 在调用 least/greatest 前求值参数，即使某个参数为 NULL。
                if (!saw_null) {
                    const auto order = compare(candidate, result);
                    if (expression.operation == Op::least ? order < 0 : order > 0) result = candidate;
                }
            }
            return saw_null ? ExpressionValue{} : result;
        }
        case Op::coalesce:
            for (const auto& argument : arguments) {
                auto value = evaluate(argument);
                if (!is_null(value)) {
                    return value;
                }
            }
            return {};
        case Op::conjunction:
        case Op::disjunction: {
            const bool decisive = expression.operation == Op::disjunction;
            bool saw_null = false;
            for (const auto& argument : arguments) {
                const auto value = evaluate(argument);
                if (!is_null(value) && is_true(value) == decisive) {
                    return Int128{0, decisive};
                }
                saw_null |= is_null(value);
            }
            return saw_null ? ExpressionValue{} : ExpressionValue{Int128{0, !decisive}};
        }
        case Op::searched_case:
            for (std::size_t index = 0; index + 1 < arguments.size(); index += 2) {
                if (is_true(evaluate(arguments[index]))) {
                    return evaluate(arguments[index + 1]);
                }
            }
            return evaluate(arguments.back());
        default: break;
    }

    const auto left = evaluate(arguments.front());
    if (expression.operation == Op::is_null) {
        return Int128{0, is_null(left)};
    }
    if (is_null(left)) {
        return {};
    }
    if (expression.operation == Op::negate) {
        return Int128{0, !is_true(left)};
    }
    if (expression.operation == Op::cast) {
        const auto value = signed_value(std::get<Int128>(left));
        return checked_decimal(reduce_scale(rescale(value, expression.left_shift), expression.reduce_scale),
                               expression.precision);
    }
    if (expression.operation == Op::year) {
        const auto days = narrow_numeric(std::get<Int128>(left));
        if (days < INT32_MIN || days > INT32_MAX || !duckdb_is_finite_date({static_cast<std::int32_t>(days)})) {
            throw std::overflow_error("Trino DATE is outside the finite DuckDB date range");
        }
        const auto year = duckdb_from_date({static_cast<std::int32_t>(days)}).year;
        return Int128{year < 0 ? -1 : 0, static_cast<std::uint64_t>(year)};
    }
    if (expression.operation == Op::like) {
        return Int128{0, matches_like(std::get<std::string_view>(left), std::get<std::string>(expression.constant), expression.escape)};
    }
    if (expression.operation == Op::in) {
        bool saw_null = false;
        for (std::size_t index = 1; index < arguments.size(); ++index) {
            const auto candidate = evaluate(arguments[index]);
            if (!is_null(candidate) && compare(left, candidate) == 0) {
                return Int128{0, 1};
            }
            saw_null |= is_null(candidate);
        }
        return saw_null ? ExpressionValue{} : ExpressionValue{Int128{0, 0}};
    }

    const auto right = evaluate(arguments[1]);
    if (is_null(right)) {
        return {};
    }
    if (expression.operation == Op::substring) {
        const auto length = evaluate(arguments[2]);
        if (is_null(length)) {
            return {};
        }
        return substring(std::get<std::string_view>(left), narrow_numeric(std::get<Int128>(right)),
                         narrow_numeric(std::get<Int128>(length)));
    }
    switch (expression.operation) {
        case Op::equal: return Int128{0, compare(left, right) == 0};
        case Op::less: return Int128{0, compare(left, right) < 0};
        case Op::less_equal: return Int128{0, compare(left, right) <= 0};
        default: break;
    }
    const auto left_number = std::get<Int128>(left);
    const auto a = signed_value(left_number);
    const auto b = signed_value(std::get<Int128>(right));
    switch (expression.operation) {
        case Op::subtract_bigint: {
            std::int64_t result;
            if (__builtin_sub_overflow(narrow_numeric(left_number), narrow_numeric(std::get<Int128>(right)), &result)) {
                throw std::overflow_error("Trino BIGINT subtraction overflow");
            }
            return from_bits(static_cast<UnsignedWide>(result));
        }
        case Op::add:
        case Op::subtract: {
            const auto aligned_left = rescale(a, expression.left_shift);
            const auto aligned_right = rescale(b, expression.right_shift);
            Wide result;
            const bool overflow = expression.operation == Op::add
                ? __builtin_add_overflow(aligned_left, aligned_right, &result)
                : __builtin_sub_overflow(aligned_left, aligned_right, &result);
            if (overflow) {
                throw std::overflow_error("Trino DECIMAL arithmetic overflow");
            }
            return checked_decimal(result, expression.precision);
        }
        case Op::divide_round:
            if (b <= 0 || b > INT64_MAX) {
                throw std::invalid_argument("Trino rounding requires a positive BIGINT divisor");
            }
            return rounded_average(left_number, 0, static_cast<std::int64_t>(b), expression.precision);
        case Op::divide_decimal: return divide_decimal(a, b, expression.left_shift, expression.precision);
        case Op::multiply: {
            Wide product;
            if (__builtin_mul_overflow(a, b, &product)) {
                throw std::overflow_error("Trino decimal multiplication overflow");
            }
            return checked_decimal(reduce_scale(product, expression.reduce_scale), expression.precision);
        }
        default: throw std::invalid_argument("Unsupported numeric expression");
    }
}

// 把已校验表达式求值为未缩放整数。NULL 与可表示为 NULL 的数值结果统一返回 nullopt；
// DECIMAL 调用方仍需结合表达式的 precision/scale，不能把返回整数直接当作 SQL 十进制值。
std::optional<Int128> evaluate_numeric(const ScalarExpression& expression, const protocol::ProjectionPage& columns,
                                      std::size_t row)
{
    const auto value = evaluate_expression(expression, columns, row);
    return is_null(value) ? std::nullopt : std::optional<Int128>(std::get<Int128>(value));
}

namespace {

// 判断单个 ScanDomain 是否包含当前行。NULL 行不进入任何区间，只按 null_allowed
// 决定是否保留；非 NULL 行按 OR 合并区间，并严格保留每个端点的开闭语义。
bool matches(const plan::ScanDomain& domain, const std::vector<ProjectionColumn>& columns, std::size_t row)
{
    const auto value = read_value(columns.at(domain.channel), row);
    if (is_null(value)) {
        return domain.null_allowed;
    }
    return std::any_of(domain.ranges.begin(), domain.ranges.end(), [&](const auto& range) {
        const auto lower = from_constant(range.lower);
        if (!is_null(lower) && compare(value, lower) < (range.include_lower ? 0 : 1)) {
            return false;
        }
        const auto upper = from_constant(range.upper);
        return is_null(upper) || compare(value, upper) <= (range.include_upper ? 0 : -1);
    });
}

}

// 先执行各 ScanDomain 的 AND 约束，再求值 residual filter。NULL 和 SQL UNKNOWN 都不保留；
// constraints 已由计划绑定层转换为可直接比较的区间，运行期不重新解释 Trino 表达式。
bool matches_scan(const std::optional<ScalarExpression>& filter,
                  const std::vector<plan::ScanDomain>& constraints,
                  const protocol::ProjectionPage& columns, std::size_t row)
{
    if (!std::all_of(constraints.begin(), constraints.end(), [&](const auto& constraint) {
            return matches(constraint, columns, row);
        })) {
        return false;
    }
    return !filter || is_true(evaluate_expression(*filter, columns, row));
}

}
