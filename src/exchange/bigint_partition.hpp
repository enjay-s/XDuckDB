#pragma once

#include "protocol/bigint_page.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace xduckdb::exchange {

// Trino 484 FIXED/HASH 的单个 BIGINT 键。bucket 与输出 partition 可以不同。
std::uint32_t bigint_partition(std::optional<std::int64_t> key,
                               const std::vector<std::uint32_t>& bucket_to_partition);

std::uint32_t hash_partition(const std::vector<protocol::ProjectionColumn>& columns, std::size_t row,
                             const std::vector<std::size_t>& keys, const std::vector<std::uint32_t>& bucket_to_partition);

}
