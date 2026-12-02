#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xduckdb::protocol {

using BigintColumn = std::vector<std::optional<std::int64_t>>;

// Trino 484 未压缩、未加密、单 LONG_ARRAY 列的序列化 Page；HTTP 响应封装单独处理。
std::string encode_bigint_page(const BigintColumn& values);
BigintColumn decode_bigint_page(std::string_view bytes);

// 484 结果响应体。默认启用与 Trino ABORT 模式一致的完整性校验。
std::string encode_bigint_pages(const std::vector<BigintColumn>& pages, bool checksum = true);
std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum = true);
std::string frame_serialized_pages(const std::vector<std::string>& pages, bool checksum = true);

}
