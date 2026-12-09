// DECIMAL 聚合状态的多字累加、跨部分状态合并和 Trino VARBINARY 状态编解码。
// 溢出进位单独保存，最终平均值可以在 128 位结果之外保留 2^128 倍数。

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

// 以小端写入一个 64 位字。
void append_word(std::string& result, std::uint64_t word)
{
    for (unsigned byte = 0; byte < 8; ++byte) {
        result += static_cast<char>(word >> (8 * byte));
    }
}

// 从状态字节的指定偏移读取小端 64 位字，调用方必须保证偏移和长度合法。
std::uint64_t read_word(std::string_view state, std::size_t offset)
{
    std::uint64_t word = 0;
    for (unsigned byte = 0; byte < 8; ++byte) {
        word |= static_cast<std::uint64_t>(static_cast<unsigned char>(state[offset + byte])) << (8 * byte);
    }
    return word;
}

}

// 累加一个 DECIMAL 值并更新 128 位溢出进位；计数溢出由调用方另行处理。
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

// 累加一行非空 DECIMAL 并增加计数。
void DecimalSum::add(Int128 value)
{
    if (count_ == INT64_MAX) {
        throw std::overflow_error("Trino DECIMAL aggregate count overflow");
    }
    accumulate(value, 0);
    ++count_;
}

// 合并另一个部分聚合状态的和、溢出和计数。
void DecimalSum::combine(const DecimalSum& other)
{
    if (other.count_ > INT64_MAX - count_) {
        throw std::overflow_error("Trino DECIMAL aggregate count overflow");
    }
    accumulate(other.sum_, other.overflow_);
    count_ += other.count_;
}

// 合并已经解码出的总和与计数，供 FINAL 聚合使用。
void DecimalSum::merge_sum(Int128 sum, std::int64_t count)
{
    if (count <= 0 || count > INT64_MAX - count_) {
        throw std::overflow_error("Invalid Trino DECIMAL aggregate count");
    }
    accumulate(sum, 0);
    count_ += count;
}

// 扫描并累加本地投影页中满足过滤条件的 DECIMAL 值，NULL 值跳过。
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

// 按长度合同解码单个部分状态；average 状态额外包含 count 和 overflow 字。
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

// 解码 Trino 聚合 Page 中的 VARBINARY 状态列并合并每个非空状态。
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

// 序列化最小必要的状态字；count 为 0 时返回 nullopt，表示没有可合并输入。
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

// 计算最终 SUM 或 AVG，并按目标精度检查溢出和四舍五入。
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

// 输出 PARTIAL 的 VARBINARY 状态 Page 或 FINAL 的 DECIMAL 结果 Page。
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
