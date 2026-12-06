#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>

namespace xduckdb::protocol {

inline constexpr std::size_t result_buffer_bytes = 1024 * 1024;
inline constexpr std::size_t default_exchange_request_bytes = 64 * 1024;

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
