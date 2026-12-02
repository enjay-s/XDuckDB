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

}
