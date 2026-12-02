#include "protocol/bigint_page.hpp"

#include "zstd/common/xxhash.hpp"
#include <openssl/evp.h>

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

template <typename Column>
bool append_validity(std::string& body, const Column& values, std::size_t& valid_count)
{
    std::vector<std::uint64_t> validity((values.size() + 63) / 64);
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i]) {
            validity[i / 64] |= std::uint64_t{1} << (i % 64);
            ++valid_count;
        }
    }
    append(body, values.size(), 4);
    const bool has_null = valid_count != values.size();
    append(body, has_null, 1);
    if (has_null) {
        for (const auto word : validity) {
            append(body, word, 8);
        }
    }
    return has_null;
}

void append_column(std::string& body, const BigintColumn& values)
{
    append(body, encoding_name.size(), 4);
    body += encoding_name;
    std::size_t valid_count = 0;
    if (append_validity(body, values, valid_count)) {
        append(body, valid_count, 4);
    }
    for (const auto& value : values) {
        if (value) {
            append(body, static_cast<std::uint64_t>(*value), 8);
        }
    }
}

void append_column(std::string& body, const VarcharColumn& values)
{
    constexpr std::string_view name = "VARIABLE_WIDTH";
    append(body, name.size(), 4);
    body += name;
    std::size_t valid_count = 0;
    append_validity(body, values, valid_count);
    append(body, valid_count, 4);
    std::size_t offset = 0;
    for (const auto& value : values) {
        if (value) {
            if (value->size() > max_response_bytes - offset) {
                throw std::invalid_argument("Trino VARCHAR payload exceeds the byte limit");
            }
            offset += value->size();
            append(body, offset, 4);
        }
    }
    for (const auto& value : values) {
        if (value) {
            body.append(*value);
        }
    }
}

std::string wrap_page(std::string body, std::size_t positions)
{
    if (body.size() > max_response_bytes - 12) {
        throw std::invalid_argument("Trino page exceeds the byte limit");
    }
    std::string output;
    append(output, positions, 4);
    append(output, body.size(), 4);
    append(output, body.size(), 4);
    output += body;
    return output;
}

BigintColumn read_column(std::string_view& bytes, std::uint64_t positions)
{
    if (read(bytes, 4) != encoding_name.size() ||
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
    if (expected > positions || expected * 8 > bytes.size()) {
        throw std::invalid_argument("Invalid Trino BIGINT column size");
    }
    BigintColumn result(positions);
    std::size_t actual = 0;
    for (std::size_t i = 0; i < positions; ++i) {
        if ((validity[i / 64] >> (i % 64)) & 1) {
            if (actual == expected) {
                throw std::invalid_argument("Invalid Trino BIGINT validity bitmap");
            }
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

std::string decode_block_base64(std::string_view encoded)
{
    if (encoded.empty() || encoded.size() > 8192 || encoded.size() % 4 != 0) {
        throw std::invalid_argument("Invalid Trino scalar block size");
    }
    std::string decoded(encoded.size() / 4 * 3, '\0');
    const auto size = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(decoded.data()),
                                      reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    const auto padding = encoded.substr(encoded.size() - 2) == "==" ? 2 : encoded.back() == '=' ? 1 : 0;
    if (size < padding) {
        throw std::invalid_argument("Invalid Trino scalar block base64");
    }
    decoded.resize(size - padding);
    std::string canonical(encoded.size() + 1, '\0');
    const auto written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(canonical.data()),
                                        reinterpret_cast<const unsigned char*>(decoded.data()), decoded.size());
    if (std::string_view(canonical.data(), written) != encoded) {
        throw std::invalid_argument("Invalid Trino scalar block base64");
    }
    return decoded;
}

Scalar read_scalar(std::string_view& bytes, bool varchar, unsigned positions)
{
    if (!varchar) {
        const auto values = read_column(bytes, positions);
        return !values.empty() && values.front() ? Scalar(*values.front()) : Scalar{};
    }
    if (take(bytes, read(bytes, 4)) != "VARIABLE_WIDTH" || read(bytes, 4) != positions) {
        throw std::invalid_argument("Unsupported Trino VARCHAR scalar block");
    }
    const auto nullable = read(bytes, 1);
    if (nullable > 1 || (positions == 0 && nullable != 0)) {
        throw std::invalid_argument("Invalid Trino VARCHAR scalar null flag");
    }
    const auto valid = nullable ? read(bytes, 8) : positions;
    if (valid > positions || read(bytes, 4) != valid) {
        throw std::invalid_argument("Invalid Trino VARCHAR scalar offset count");
    }
    if (valid == 0) {
        return {};
    }
    return std::string(take(bytes, read(bytes, 4)));
}

}

Scalar decode_scalar_block(std::string_view base64, bool varchar, unsigned positions)
{
    const auto decoded = decode_block_base64(base64);
    std::string_view bytes(decoded);
    if (positions != 1 && (positions != 2 || take(bytes, read(bytes, 4)) != "RLE" || read(bytes, 4) != positions)) {
        throw std::invalid_argument("Expected Trino equal-bound RLE block");
    }
    auto result = read_scalar(bytes, varchar, 1);
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino scalar block");
    }
    return result;
}

void require_empty_scalar_block(std::string_view base64, bool varchar)
{
    const auto decoded = decode_block_base64(base64);
    std::string_view bytes(decoded);
    read_scalar(bytes, varchar, 0);
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after empty Trino block");
    }
}

std::string encode_bigint_columns(const BigintPage& columns)
{
    if (columns.empty() || columns.size() > max_bigint_channels || columns.front().size() > max_positions) {
        throw std::invalid_argument("Trino BIGINT page exceeds the component size limit");
    }
    const auto positions = columns.front().size();
    std::string body;
    append(body, columns.size(), 4);
    for (const auto& column : columns) {
        if (column.size() != positions) {
            throw std::invalid_argument("Trino BIGINT columns have different position counts");
        }
        append_column(body, column);
    }
    return wrap_page(std::move(body), positions);
}

std::string encode_projection(const std::vector<ProjectionColumn>& columns, std::size_t positions)
{
    if (columns.empty() || columns.size() > max_bigint_channels || positions > max_positions) {
        throw std::invalid_argument("Trino projection page exceeds the component size limit");
    }
    std::string body;
    append(body, columns.size(), 4);
    for (const auto& column : columns) {
        std::visit([&](const auto& values) {
            if (values.size() != positions) {
                throw std::invalid_argument("Trino projection columns have different position counts");
            }
            append_column(body, values);
        }, column);
    }
    return wrap_page(std::move(body), positions);
}

BigintPage decode_bigint_columns(std::string_view bytes)
{
    const auto positions = read(bytes, 4);
    const auto raw_size = read(bytes, 4);
    const auto stored_size = read(bytes, 4);
    if (positions > max_positions || raw_size != stored_size || stored_size != bytes.size()) {
        throw std::invalid_argument("Unsupported Trino BIGINT page header");
    }
    const auto channels = read(bytes, 4);
    if (channels == 0 || channels > max_bigint_channels) {
        throw std::invalid_argument("Unsupported Trino BIGINT channel count");
    }
    BigintPage columns;
    columns.reserve(channels);
    for (std::size_t channel = 0; channel < channels; ++channel) {
        columns.push_back(read_column(bytes, positions));
    }
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino BIGINT columns");
    }
    return columns;
}

std::string encode_bigint_page(const BigintColumn& values)
{
    // 保留单列热路径，避免把已有列复制成一页。
    if (values.size() > max_positions) {
        throw std::invalid_argument("Trino BIGINT page exceeds the component position limit");
    }
    std::string body;
    append(body, 1, 4);
    append_column(body, values);
    return wrap_page(std::move(body), values.size());
}

BigintColumn decode_bigint_page(std::string_view bytes)
{
    auto columns = decode_bigint_columns(bytes);
    if (columns.size() != 1) {
        throw std::invalid_argument("Expected one Trino BIGINT channel");
    }
    return std::move(columns.front());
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

std::vector<BigintPage> decode_bigint_column_pages(std::string_view body, bool checksum)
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
    std::vector<BigintPage> pages;
    for (std::size_t i = 0; i < count; ++i) {
        auto probe = body;
        read(probe, 8);
        const auto payload_size = read(probe, 4);
        if (payload_size > probe.size()) {
            throw std::invalid_argument("Truncated Trino page payload");
        }
        pages.push_back(decode_bigint_columns(take(body, header_size + payload_size)));
    }
    if (!body.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino pages");
    }
    return pages;
}

std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum)
{
    auto decoded = decode_bigint_column_pages(body, checksum);
    std::vector<BigintColumn> pages;
    pages.reserve(decoded.size());
    for (auto& page : decoded) {
        if (page.size() != 1) {
            throw std::invalid_argument("Expected one Trino BIGINT channel");
        }
        pages.push_back(std::move(page.front()));
    }
    return pages;
}

}
