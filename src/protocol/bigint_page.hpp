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
using VarcharColumn = std::vector<std::optional<std::string_view>>;
using ProjectionColumn = std::variant<BigintColumn, VarcharColumn>;
inline constexpr std::size_t max_bigint_channels = 16;

// Trino 484 未压缩、未加密、单 LONG_ARRAY 列的序列化 Page；HTTP 响应封装单独处理。
std::string encode_bigint_page(const BigintColumn& values);
BigintColumn decode_bigint_page(std::string_view bytes);
std::string encode_bigint_columns(const BigintPage& columns);
std::string encode_projection(const std::vector<ProjectionColumn>& columns, std::size_t positions);
BigintPage decode_bigint_columns(std::string_view bytes);
std::vector<BigintPage> decode_bigint_column_pages(std::string_view body, bool checksum = true);

// 484 结果响应体。默认启用与 Trino ABORT 模式一致的完整性校验。
std::string encode_bigint_pages(const std::vector<BigintColumn>& pages, bool checksum = true);
std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum = true);
std::string frame_serialized_pages(const std::vector<std::string>& pages, bool checksum = true);

}
