#pragma once

#include "protocol/bigint_page.hpp"

namespace xduckdb::engine::decimal {

using protocol::Int128;
using Wide = __int128;
using UnsignedWide = unsigned __int128;

UnsignedWide bits(Int128 value);
Int128 from_bits(UnsignedWide value);
Wide signed_value(Int128 value);
bool fits_decimal(Int128 value, std::uint8_t precision);
Int128 divide_decimal(Wide left, Wide right, std::uint8_t scale_shift, std::uint8_t precision);
Int128 checked_decimal(Wide value, std::uint8_t precision);
Wide rescale(Wide value, std::uint8_t shift);
Wide reduce_scale(Wide value, std::uint8_t shift);
Int128 rounded_average(Int128 value, std::int64_t carry, std::int64_t count, std::uint8_t precision);
std::int64_t narrow_numeric(Int128 value);

}
