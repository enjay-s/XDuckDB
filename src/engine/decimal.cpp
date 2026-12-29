// DECIMAL 的 128 位定点运算与 Trino 精度、刻度和舍入合同。
// 本文件只处理值表示和溢出判断，不负责 SQL 类型声明或 Page 编码。

#include "engine/decimal.hpp"

#include <array>
#include <cstring>
#include <stdexcept>

namespace xduckdb::engine::decimal {

// 将 DuckDB 的 high/low 有符号表示转换为无符号 128 位位模式。
UnsignedWide bits(Int128 value)
{
    return (static_cast<UnsignedWide>(static_cast<std::uint64_t>(value.high)) << 64) | value.low;
}

// 按位恢复 high/low；调用方必须已经确认结果仍处于目标精度。
Int128 from_bits(UnsignedWide value)
{
    const auto upper_bits = static_cast<std::uint64_t>(value >> 64);
    std::int64_t upper;
    std::memcpy(&upper, &upper_bits, sizeof(upper));
    return {upper, static_cast<std::uint64_t>(value)};
}

// 把无符号位模式重解释为有符号 128 位整数，供有符号运算使用。
Wide signed_value(Int128 value)
{
    const auto repr = bits(value);
    Wide result;
    std::memcpy(&result, &repr, sizeof(result));
    return result;
}

namespace {

// 高基数 FINAL 聚合会逐组检查精度，复用编译期算好的 10^0 到 10^38。
UnsignedWide power_of_ten(std::uint8_t precision)
{
    static constexpr auto powers = [] {
        std::array<UnsignedWide, 39> values{1};
        for (std::size_t i = 1; i < values.size(); ++i) values[i] = values[i - 1] * 10;
        return values;
    }();
    if (precision >= powers.size()) throw std::overflow_error("Trino DECIMAL precision exceeds 38");
    return powers[precision];
}

// 返回有符号 128 位整数的绝对值；最小负数由无符号取负处理。
UnsignedWide magnitude(Wide value)
{
    const auto repr = static_cast<UnsignedWide>(value);
    return value < 0 ? UnsignedWide{0} - repr : repr;
}

}

// 判断定点值是否小于目标精度允许的 10^precision。
bool fits_decimal(Int128 value, std::uint8_t precision)
{
    const auto magnitude = value.high < 0 ? UnsignedWide{0} - bits(value) : bits(value);
    return magnitude < power_of_ten(precision);
}

// 计算 Trino DECIMAL 除法并按 scale_shift 扩展小数位。
// right 为零或结果超过 precision 时抛出可映射为查询错误的异常。
Int128 divide_decimal(Wide left, Wide right, std::uint8_t scale_shift, std::uint8_t precision)
{
    if (right == 0) {
        throw std::domain_error("Trino DECIMAL division by zero");
    }
    if (scale_shift >= 38) {
        throw std::overflow_error("Trino DECIMAL dividend rescale overflow");
    }
    const auto divisor = magnitude(right);
    const auto dividend = magnitude(left);
    auto quotient = dividend / divisor;
    auto remainder = dividend % divisor;
    const auto limit = power_of_ten(precision);
    if (quotient >= limit) {
        throw std::overflow_error("Trino DECIMAL divide overflow");
    }

    // 每次只拼一位。被除数扩展到目标小数位时可超过 128 位，余数始终小于除数。
    for (unsigned index = 0; index < scale_shift; ++index) {
        unsigned digit;
        if (remainder <= ~UnsignedWide{0} / 10) {
            const auto scaled = remainder * 10;
            digit = static_cast<unsigned>(scaled / divisor);
            remainder = scaled % divisor;
        } else {
            const auto addend = remainder;
            remainder = 0;
            digit = 0;
            for (unsigned step = 0; step < 10; ++step) {
                remainder += addend;
                if (remainder >= divisor) {
                    remainder -= divisor;
                    ++digit;
                }
            }
        }
        if (quotient > (limit - 1 - digit) / 10) {
            throw std::overflow_error("Trino DECIMAL divide overflow");
        }
        quotient = quotient * 10 + digit;
    }
    if (remainder >= divisor - remainder && ++quotient >= limit) {
        throw std::overflow_error("Trino DECIMAL divide rounding overflow");
    }
    return from_bits((left < 0) != (right < 0) ? UnsignedWide{0} - quotient : quotient);
}

// 将 128 位中间结果收敛到声明精度，并拒绝无法表示的值。
Int128 checked_decimal(Wide value, std::uint8_t precision)
{
    const auto result = from_bits(static_cast<UnsignedWide>(value));
    if (!fits_decimal(result, precision)) {
        throw std::overflow_error("Trino DECIMAL precision overflow");
    }
    return result;
}

// 将定点数乘以 10^shift；乘法溢出时抛出，避免静默回绕。
Wide rescale(Wide value, std::uint8_t shift)
{
    Wide result;
    if (__builtin_mul_overflow(value, static_cast<Wide>(power_of_ten(shift)), &result)) {
        throw std::overflow_error("Trino DECIMAL rescale overflow");
    }
    return result;
}

// 缩小小数刻度并按四舍五入收敛；shift 为 0 时保持原值。
Wide reduce_scale(Wide value, std::uint8_t shift)
{
    if (shift == 0) {
        return value;
    }
    const auto divisor = power_of_ten(shift);
    const auto absolute = magnitude(value);
    const auto rounded = absolute / divisor + (absolute % divisor >= divisor / 2);
    return value < 0 ? -static_cast<Wide>(rounded) : static_cast<Wide>(rounded);
}

// 计算部分聚合的 DECIMAL 平均值，carry 表示 2^128 的倍数。
// 多字除法保留溢出进位，最终超出目标精度时抛出溢出错误。
Int128 rounded_average(Int128 value, std::int64_t carry, std::int64_t count, std::uint8_t precision)
{
    // Trino 把 carry 解释为 2^128 的倍数。按 64 位字做除法以保留溢出后仍可表示的平均值。
    std::array<std::uint64_t, 3> magnitude{value.low, static_cast<std::uint64_t>(value.high),
        static_cast<std::uint64_t>(carry) - (value.high < 0 ? 1 : 0)};
    const bool negative = carry < 0 || (carry == 0 && value.high < 0);
    if (negative) {
        std::uint64_t increment = 1;
        for (auto& word : magnitude) {
            word = ~word + increment;
            increment = increment && word == 0;
        }
    }
    UnsignedWide remainder = 0;
    for (auto word = magnitude.rbegin(); word != magnitude.rend(); ++word) {
        const auto dividend = (remainder << 64) | *word;
        *word = static_cast<std::uint64_t>(dividend / count);
        remainder = dividend % count;
    }
    const auto quotient = (static_cast<UnsignedWide>(magnitude[1]) << 64) | magnitude[0];
    const auto limit = power_of_ten(precision);
    const bool round_up = remainder * 2 >= static_cast<std::uint64_t>(count);
    if (magnitude[2] != 0 || quotient >= limit || (round_up && quotient == limit - 1)) {
        throw std::overflow_error("Trino DECIMAL average overflow");
    }
    const auto rounded = quotient + round_up;
    return from_bits(negative ? UnsignedWide{0} - rounded : rounded);
}

// 将已通过类型合同的 DECIMAL 收敛为 BIGINT；越界必须报错而不是截断。
std::int64_t narrow_numeric(Int128 value)
{
    const auto number = signed_value(value);
    if (number < INT64_MIN || number > INT64_MAX) {
        throw std::overflow_error("Trino value exceeds BIGINT");
    }
    return static_cast<std::int64_t>(number);
}

}
