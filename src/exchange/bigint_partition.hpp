#pragma once

#include "protocol/bigint_page.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace xduckdb::exchange {

// Trino 484 FIXED/HASH 的单个 BIGINT 键。bucket 与输出 partition 可以不同。
// NULL 键仍参与分区哈希；bucket_to_partition 负责把 Coordinator bucket 映射到本 Worker 缓冲。
std::uint32_t bigint_partition(std::optional<std::int64_t> key,
                               const std::vector<std::uint32_t>& bucket_to_partition);

// 按一行中的多个分区键计算复合 HASH，再映射到输出分区。
// keys 为空时由调用方保证走单分区或广播合同，不在此函数静默选择。
std::uint32_t hash_partition(const std::vector<protocol::ProjectionColumn>& columns, std::size_t row,
                             const std::vector<std::size_t>& keys, const std::vector<std::uint32_t>& bucket_to_partition);

}
