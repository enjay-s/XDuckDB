#include "protocol/bigint_page.hpp"

#include "zstd/common/xxhash.hpp"

#include <cstring>
#include <stdexcept>

namespace xduckdb::protocol {
namespace {

constexpr std::string_view encoding_name = "LONG_ARRAY";
constexpr std::size_t max_positions = 65536;
constexpr std::size_t max_response_bytes = 32 * 1024 * 1024;
constexpr std::uint32_t pages_magic = 0xfea4f001;
constexpr std::uint64_t no_checksum = 0x0123456789abcdef;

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

std::uint64_t pages_checksum(std::string_view serialized_pages, bool enabled)
{
    if (!enabled) {
        return no_checksum;
    }
    const auto checksum = duckdb_zstd::XXH64(serialized_pages.data(), serialized_pages.size(), 0);
    return checksum == no_checksum ? checksum + 1 : checksum;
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

std::string encode_bigint_pages(const std::vector<BigintColumn>& pages, bool checksum)
{
    std::vector<std::string> serialized;
    serialized.reserve(pages.size());
    for (const auto& page : pages) {
        serialized.push_back(encode_bigint_page(page));
    }
    return frame_serialized_pages(serialized, checksum);
}

std::string frame_serialized_pages(const std::vector<std::string>& pages, bool checksum)
{
    std::string payload;
    for (const auto& serialized : pages) {
        if (serialized.size() > max_response_bytes - 16 - payload.size()) {
            throw std::invalid_argument("Trino pages response exceeds the component byte limit");
        }
        payload += serialized;
    }
    std::string body;
    append(body, pages_magic, 4);
    append(body, pages_checksum(payload, checksum), 8);
    append(body, pages.size(), 4);
    body += payload;
    return body;
}

std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum)
{
    if (body.size() > max_response_bytes || read(body, 4) != pages_magic) {
        throw std::invalid_argument("Unsupported Trino pages response");
    }
    const auto expected_checksum = read(body, 8);
    const auto count = read(body, 4);
    constexpr std::size_t header_size = 12;
    if (count > body.size() / header_size || expected_checksum != pages_checksum(body, checksum)) {
        throw std::invalid_argument("Invalid Trino pages count or checksum");
    }
    std::vector<BigintColumn> pages;
    for (std::size_t i = 0; i < count; ++i) {
        auto probe = body;
        read(probe, 8);
        const auto payload_size = read(probe, 4);
        if (payload_size > probe.size()) {
            throw std::invalid_argument("Truncated Trino page payload");
        }
        pages.push_back(decode_bigint_page(take(body, header_size + payload_size)));
    }
    if (!body.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino pages");
    }
    return pages;
}

}
