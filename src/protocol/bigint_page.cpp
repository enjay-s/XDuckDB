#include "protocol/bigint_page.hpp"

#include <cstring>
#include <stdexcept>

namespace xduckdb::protocol {
namespace {

constexpr std::string_view encoding_name = "LONG_ARRAY";
constexpr std::size_t max_positions = 65536;

void append(std::string& output, std::uint64_t value, unsigned width)
{
    for (unsigned byte = 0; byte < width; ++byte) {
        output += static_cast<char>((value >> (byte * 8)) & 0xff);
    }
}

std::string_view take(std::string_view& input, std::size_t size)
{
    if (size > input.size()) {
        throw std::invalid_argument("Truncated Trino BIGINT page");
    }
    const auto result = input.substr(0, size);
    input.remove_prefix(size);
    return result;
}

std::uint64_t read(std::string_view& input, unsigned width)
{
    const auto bytes = take(input, width);
    std::uint64_t result = 0;
    for (unsigned byte = 0; byte < width; ++byte) {
        result |= std::uint64_t(static_cast<unsigned char>(bytes[byte])) << (byte * 8);
    }
    return result;
}

}

std::string encode_bigint_page(const BigintColumn& values)
{
    if (values.size() > max_positions) {
        throw std::invalid_argument("Trino BIGINT page exceeds the component position limit");
    }
    std::size_t valid_count = 0;
    std::vector<std::uint64_t> validity((values.size() + 63) / 64);
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i]) {
            validity[i / 64] |= std::uint64_t{1} << (i % 64);
            ++valid_count;
        }
    }
    std::string body;
    append(body, 1, 4);
    append(body, encoding_name.size(), 4);
    body += encoding_name;
    append(body, values.size(), 4);
    const bool has_null = valid_count != values.size();
    append(body, has_null, 1);
    if (has_null) {
        for (const auto word : validity) {
            append(body, word, 8);
        }
        append(body, valid_count, 4);
    }
    for (const auto& value : values) {
        if (value) {
            append(body, static_cast<std::uint64_t>(*value), 8);
        }
    }
    std::string output;
    append(output, values.size(), 4);
    append(output, body.size(), 4);
    append(output, body.size(), 4);
    output += body;
    return output;
}

BigintColumn decode_bigint_page(std::string_view bytes)
{
    const auto positions = read(bytes, 4);
    const auto raw_size = read(bytes, 4);
    const auto stored_size = read(bytes, 4);
    if (positions > max_positions || raw_size != stored_size || stored_size != bytes.size() ||
        read(bytes, 4) != 1 || read(bytes, 4) != encoding_name.size() ||
        take(bytes, encoding_name.size()) != encoding_name || read(bytes, 4) != positions) {
        throw std::invalid_argument("Unsupported Trino BIGINT page encoding");
    }
    const auto nullable = read(bytes, 1);
    if (nullable > 1) {
        throw std::invalid_argument("Invalid Trino BIGINT validity flag");
    }
    std::vector<std::uint64_t> validity((positions + 63) / 64, UINT64_MAX);
    if (nullable) {
        for (auto& word : validity) {
            word = read(bytes, 8);
        }
    }
    const auto expected = nullable ? read(bytes, 4) : positions;
    if (expected > positions || expected * 8 != bytes.size()) {
        throw std::invalid_argument("Invalid Trino BIGINT column size");
    }
    BigintColumn result(positions);
    std::size_t actual = 0;
    for (std::size_t i = 0; i < positions; ++i) {
        if ((validity[i / 64] >> (i % 64)) & 1) {
            const auto bits = read(bytes, 8);
            std::int64_t value;
            std::memcpy(&value, &bits, sizeof(value));
            result[i] = value;
            ++actual;
        }
    }
    if (actual != expected) {
        throw std::invalid_argument("Invalid Trino BIGINT validity bitmap");
    }
    return result;
}

}
