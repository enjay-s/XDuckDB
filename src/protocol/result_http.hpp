#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace xduckdb::protocol {

inline constexpr std::size_t result_buffer_bytes = 1024 * 1024;
inline constexpr std::size_t serialized_pages_header_bytes = 16;
inline constexpr std::size_t max_result_response_bytes = result_buffer_bytes + serialized_pages_header_bytes;
inline constexpr std::size_t default_exchange_request_bytes = 64 * 1024;

// 解析 Trino result token。token 是从 0 开始的非负整数，超过 int64 范围时按协议错误拒绝。
// 调用方传入的 string_view 只需在解析期间有效；函数返回数值，不保存源字符串。
inline std::uint64_t page_token(std::string_view source)
{
    std::uint64_t value = 0;
    const auto* end = source.data() + source.size();
    const auto converted = std::from_chars(source.data(), end, value);
    if (converted.ec != std::errc{} || converted.ptr != end || value > INT64_MAX) {
        throw std::invalid_argument("Invalid Trino result token");
    }
    return value;
}

}
