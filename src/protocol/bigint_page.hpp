#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace xduckdb::protocol {

using BigintColumn = std::vector<std::optional<std::int64_t>>;
using BigintPage = std::vector<BigintColumn>;
using Int32Column = std::vector<std::optional<std::int32_t>>;
using ByteColumn = std::vector<std::optional<std::int8_t>>;
using BooleanColumn = std::vector<std::optional<bool>>;
struct Int128 {
    std::int64_t high;
    std::uint64_t low;
};
using Int128Column = std::vector<std::optional<Int128>>;
// 编解码只借用变长值的二进制载荷。VARCHAR 和 VARBINARY 的物理编码相同。
using VarcharColumn = std::vector<std::optional<std::string_view>>;
using ProjectionColumn = std::variant<BigintColumn, VarcharColumn, Int32Column, Int128Column, ByteColumn, BooleanColumn>;
using ProjectionPage = std::vector<ProjectionColumn>;
enum class BlockType { long_array, variable_width, int_array, int128_array, bit_array };
struct PageProjection {
    std::vector<BlockType> input_layout;
    std::vector<std::size_t> output_channels;

    ProjectionPage decode(std::string_view bytes) const;
};
using Scalar = std::variant<std::monostate, std::int64_t, std::string>;
inline constexpr std::size_t max_bigint_channels = 16;

// Trino 484 未压缩、未加密、单 LONG_ARRAY 列的序列化 Page；HTTP 响应封装单独处理。
std::string encode_bigint_page(const BigintColumn& values);
BigintColumn decode_bigint_page(std::string_view bytes);
std::string encode_bigint_columns(const BigintPage& columns);
std::string encode_projection(const std::vector<ProjectionColumn>& columns, std::size_t positions);
// 字符串视图在输入序列化 Page 的内存释放前有效。
ProjectionPage decode_projection(std::string_view bytes);
void require_projection_layout(const ProjectionPage& columns, const std::vector<BlockType>& layout);
ProjectionColumn empty_column(BlockType type);
ProjectionPage empty_projection(const ProjectionPage& columns);
void append_projection_row(ProjectionPage& destination, const ProjectionPage& source, std::size_t row);
std::size_t projection_row_bytes(const ProjectionPage& columns, std::size_t row);
ProjectionColumn decode_numeric_block(std::string_view base64, std::size_t positions);
std::optional<std::string> decode_variable_block(std::string_view base64);
std::vector<std::optional<std::string>> decode_variable_block(std::string_view base64, std::size_t positions);
std::optional<Int128> numeric_value(const ProjectionColumn& column, std::size_t row);
BigintPage decode_bigint_columns(std::string_view bytes);
std::vector<BigintPage> decode_bigint_column_pages(std::string_view body, bool checksum = true);
// 返回的页视图与响应体共用内存，调用方应在释放响应体前消费。
std::vector<std::string_view> split_serialized_pages(std::string_view body, bool checksum = true);
// 单值 Block 与离散等值 Domain 的双位置 RLE 使用独立的 Trino JSON Block 编码。
Scalar decode_scalar_block(std::string_view base64, bool varchar, unsigned positions = 1);
void require_empty_scalar_block(std::string_view base64, bool varchar);

// 484 结果响应体。默认启用与 Trino ABORT 模式一致的完整性校验。
std::string encode_bigint_pages(const std::vector<BigintColumn>& pages, bool checksum = true);
std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum = true);
std::string frame_serialized_pages(const std::vector<std::string>& pages, bool checksum = true);

}
