#include "exchange/bigint_partition.hpp"

#include <limits>
#include <stdexcept>

namespace xduckdb::exchange {

std::uint32_t bigint_partition(std::optional<std::int64_t> key,
                               const std::vector<std::uint32_t>& bucket_to_partition)
{
    if (bucket_to_partition.empty() || bucket_to_partition.size() > std::numeric_limits<std::int32_t>::max()) {
        throw std::invalid_argument("Invalid Trino hash bucket count");
    }
    // 对应 AbstractLongType.hash 和 HashGenerator.processRawHash。使用无符号算术保留 Java long 溢出语义。
    const auto mixed = static_cast<std::uint64_t>(key.value_or(0)) * UINT64_C(0xc2b2ae3d27d4eb4f);
    const auto raw = ((mixed << 31) | (mixed >> 33)) * UINT64_C(0x9e3779b185ebca87);
    const auto hash = static_cast<std::uint32_t>(raw ^ (raw >> 32));
    const auto bucket = (static_cast<std::uint64_t>(hash) * bucket_to_partition.size()) >> 32;
    return bucket_to_partition.at(bucket);
}

}
