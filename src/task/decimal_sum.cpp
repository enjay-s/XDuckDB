#include "task/decimal_sum.hpp"

#include "engine/decimal.hpp"
#include "engine/expression_evaluator.hpp"

#include <stdexcept>

namespace xduckdb::task {

namespace {

using protocol::Int128;
using engine::decimal::bits;
using engine::decimal::fits_decimal;
using engine::decimal::from_bits;
using engine::decimal::rounded_average;
using engine::decimal::UnsignedWide;

void append_word(std::string& result, std::uint64_t word)
{
    for (unsigned byte = 0; byte < 8; ++byte) {
        result += static_cast<char>(word >> (8 * byte));
    }
}

std::uint64_t read_word(std::string_view state, std::size_t offset)
{
    std::uint64_t word = 0;
    for (unsigned byte = 0; byte < 8; ++byte) {
        word |= static_cast<std::uint64_t>(static_cast<unsigned char>(state[offset + byte])) << (8 * byte);
    }
    return word;
}

}

void DecimalSum::accumulate(Int128 value, std::int64_t overflow)
{
    const auto result = from_bits(bits(sum_) + bits(value));
    const std::int64_t carry = sum_.high >= 0 && value.high >= 0 && result.high < 0 ? 1 :
                              sum_.high < 0 && value.high < 0 && result.high >= 0 ? -1 : 0;
    if (__builtin_add_overflow(overflow, carry, &overflow) ||
        __builtin_add_overflow(overflow_, overflow, &overflow_)) {
        throw std::overflow_error("Trino decimal aggregate state overflow");
    }
    sum_ = result;
}

void DecimalSum::add(Int128 value)
{
    if (count_ == INT64_MAX) {
        throw std::overflow_error("Trino DECIMAL aggregate count overflow");
    }
    accumulate(value, 0);
    ++count_;
}

void DecimalSum::combine(const DecimalSum& other)
{
    if (other.count_ > INT64_MAX - count_) {
        throw std::overflow_error("Trino DECIMAL aggregate count overflow");
    }
    accumulate(other.sum_, other.overflow_);
    count_ += other.count_;
}

void DecimalSum::merge_sum(Int128 sum, std::int64_t count)
{
    if (count <= 0 || count > INT64_MAX - count_) {
        throw std::overflow_error("Invalid Trino DECIMAL aggregate count");
    }
    accumulate(sum, 0);
    count_ += count;
}

void DecimalSum::add(const plan::DecimalPartialPlan& plan, const iceberg::ProjectedRows& rows)
{
    for (std::size_t row = 0; row < rows.count; ++row) {
        if (!engine::matches_scan(plan.filter, plan.constraints, rows.columns, row)) {
            continue;
        }
        if (const auto value = engine::evaluate_numeric(plan.value, rows.columns, row)) {
            add(*value);
        }
    }
}

void DecimalSum::merge(std::string_view state, bool average)
{
    if (state.size() < 8 || state.size() > (average ? 32 : 24) || state.size() % 8 != 0) {
        throw std::invalid_argument("Invalid Trino decimal aggregate state size");
    }
    const auto low = read_word(state, 0);
    const auto high = state.size() == 16 || (average ? state.size() == 32 : state.size() == 24) ? read_word(state, 8) : 0;
    const auto count = average && state.size() >= 24 ? read_word(state, state.size() - 16) : 1;
    const auto overflow = state.size() >= 24 ? read_word(state, state.size() - 8) : 0;
    if (count == 0 || count > static_cast<std::uint64_t>(INT64_MAX - count_)) {
        throw std::overflow_error("Invalid Trino DECIMAL aggregate count");
    }
    accumulate(from_bits((static_cast<UnsignedWide>(high) << 64) | low), from_bits(UnsignedWide{overflow} << 64).high);
    count_ += static_cast<std::int64_t>(count);
}

void DecimalSum::merge(std::string_view page)
{
    const auto columns = protocol::decode_projection(page);
    if (columns.size() != 1 || !std::holds_alternative<protocol::VarcharColumn>(columns.front())) {
        throw std::invalid_argument("Expected one Trino decimal aggregate state Block");
    }
    for (const auto& state : std::get<protocol::VarcharColumn>(columns.front())) {
        if (state) {
            merge(*state, false);
        }
    }
}

std::optional<std::string> DecimalSum::serialize(bool average) const
{
    if (count_ == 0) {
        return std::nullopt;
    }
    std::string bytes;
    append_word(bytes, sum_.low);
    if (sum_.high != 0 || (!average && overflow_ != 0)) {
        append_word(bytes, static_cast<std::uint64_t>(sum_.high));
    }
    if (average && (count_ != 1 || overflow_ != 0)) {
        append_word(bytes, static_cast<std::uint64_t>(count_));
        append_word(bytes, static_cast<std::uint64_t>(overflow_));
    } else if (!average && overflow_ != 0) {
        append_word(bytes, static_cast<std::uint64_t>(overflow_));
    }
    return bytes;
}

std::optional<Int128> DecimalSum::value(bool average, std::uint8_t precision) const
{
    if (count_ == 0) {
        return std::nullopt;
    }
    if (average) {
        return rounded_average(sum_, overflow_, count_, precision);
    }
    if (overflow_ != 0 || !fits_decimal(sum_, precision)) {
        throw std::overflow_error("Trino decimal sum overflow");
    }
    return sum_;
}

std::string DecimalSum::finish(bool partial) const
{
    if (partial) {
        protocol::VarcharColumn result{std::nullopt};
        const auto bytes = serialize(false);
        if (bytes) {
            result.front() = std::string_view(*bytes);
        }
        return protocol::encode_projection({result}, 1);
    }
    return protocol::encode_projection({protocol::Int128Column{value(false, 38)}}, 1);
}

}
