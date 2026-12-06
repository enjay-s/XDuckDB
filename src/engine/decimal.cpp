#include "engine/decimal.hpp"

#include <array>
#include <cstring>
#include <stdexcept>

namespace xduckdb::engine::decimal {

UnsignedWide bits(Int128 value)
{
    return (static_cast<UnsignedWide>(static_cast<std::uint64_t>(value.high)) << 64) | value.low;
}

Int128 from_bits(UnsignedWide value)
{
    const auto upper_bits = static_cast<std::uint64_t>(value >> 64);
    std::int64_t upper;
    std::memcpy(&upper, &upper_bits, sizeof(upper));
    return {upper, static_cast<std::uint64_t>(value)};
}

Wide signed_value(Int128 value)
{
    const auto repr = bits(value);
    Wide result;
    std::memcpy(&result, &repr, sizeof(result));
    return result;
}

namespace {

UnsignedWide power_of_ten(std::uint8_t precision)
{
    UnsignedWide value = 1;
    for (unsigned index = 0; index < precision; ++index) {
        value *= 10;
    }
    return value;
}

UnsignedWide magnitude(Wide value)
{
    const auto repr = static_cast<UnsignedWide>(value);
    return value < 0 ? UnsignedWide{0} - repr : repr;
}

}

bool fits_decimal(Int128 value, std::uint8_t precision)
{
    const auto magnitude = value.high < 0 ? UnsignedWide{0} - bits(value) : bits(value);
    return magnitude < power_of_ten(precision);
}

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

Int128 checked_decimal(Wide value, std::uint8_t precision)
{
    const auto result = from_bits(static_cast<UnsignedWide>(value));
    if (!fits_decimal(result, precision)) {
        throw std::overflow_error("Trino DECIMAL precision overflow");
    }
    return result;
}

Wide rescale(Wide value, std::uint8_t shift)
{
    Wide result;
    if (__builtin_mul_overflow(value, static_cast<Wide>(power_of_ten(shift)), &result)) {
        throw std::overflow_error("Trino DECIMAL rescale overflow");
    }
    return result;
}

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

std::int64_t narrow_numeric(Int128 value)
{
    const auto number = signed_value(value);
    if (number < INT64_MIN || number > INT64_MAX) {
        throw std::overflow_error("Trino value exceeds BIGINT");
    }
    return static_cast<std::int64_t>(number);
}

}
