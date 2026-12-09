// Trino HASH 分区值计算。哈希必须复刻 Java/Trino 的类型哈希和桶映射，不能使用本地通用哈希替代。

#include "exchange/bigint_partition.hpp"

#include "zstd/common/xxhash.hpp"

#include <array>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace xduckdb::exchange {
namespace {

// 复刻 Trino LongType 的 64 位哈希混合和溢出语义。
std::uint64_t hash_long(std::int64_t value)
{
    // 对应 Trino AbstractLongType.hash，保留 Java long 的溢出语义。
    const auto mixed = static_cast<std::uint64_t>(value) * UINT64_C(0xc2b2ae3d27d4eb4f);
    return ((mixed << 31) | (mixed >> 33)) * UINT64_C(0x9e3779b185ebca87);
}

// 对固定 8 字节整数位模式计算 XXH64，供 BOOLEAN、DATE 等按位值类型使用。
std::uint64_t hash_word(std::uint64_t value)
{
    std::array<unsigned char, 8> bytes;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<unsigned char>(value >> (index * 8));
    }
    return duckdb_zstd::XXH64(bytes.data(), bytes.size(), 0);
}

// 按投影列的物理类型计算单行哈希；NULL 的 Trino 哈希为 0。
std::uint64_t hash_value(const protocol::ProjectionColumn& column, std::size_t row)
{
    return std::visit([row](const auto& values) -> std::uint64_t {
        const auto& value = values.at(row);
        if (!value) {
            return 0;
        }
        using Value = typename std::decay_t<decltype(value)>::value_type;
        if constexpr (std::is_same_v<Value, std::string_view>) {
            return duckdb_zstd::XXH64(value->empty() ? "" : value->data(), value->size(), 0);
        } else if constexpr (std::is_same_v<Value, protocol::Int128>) {
            return hash_word(static_cast<std::uint64_t>(value->high)) ^ hash_word(value->low);
        } else if constexpr (std::is_same_v<Value, bool>) {
            return hash_word(*value);
        } else if constexpr (std::is_same_v<Value, std::int8_t>) {
            throw std::invalid_argument("Unsupported Trino byte array partition key");
        } else {
            return hash_long(*value);
        }
    }, column);
}

// 将 64 位原始哈希映射到实际分区编号，bucket_to_partition 处理扩容后的桶重映射。
std::uint32_t partition(std::uint64_t raw, const std::vector<std::uint32_t>& bucket_to_partition)
{
    if (bucket_to_partition.empty() || bucket_to_partition.size() > std::numeric_limits<std::int32_t>::max()) {
        throw std::invalid_argument("Invalid Trino hash bucket count");
    }
    // 对应 Trino HashGenerator.processRawHash。
    const auto hash = static_cast<std::uint32_t>(raw ^ (raw >> 32));
    const auto bucket = (static_cast<std::uint64_t>(hash) * bucket_to_partition.size()) >> 32;
    return bucket_to_partition.at(bucket);
}

}

// 单列 BIGINT 分区入口，NULL 按 Trino 合同参与哈希为 0。
std::uint32_t bigint_partition(std::optional<std::int64_t> key,
                               const std::vector<std::uint32_t>& bucket_to_partition)
{
    return partition(hash_long(key.value_or(0)), bucket_to_partition);
}

// 多键 HASH 分区入口，按计划声明的键顺序合并哈希，键通道必须已绑定到当前行。
std::uint32_t hash_partition(const std::vector<protocol::ProjectionColumn>& columns, std::size_t row,
                             const std::vector<std::size_t>& keys, const std::vector<std::uint32_t>& bucket_to_partition)
{
    if (keys.empty()) {
        throw std::invalid_argument("Trino HASH partitioning needs at least one key");
    }
    // Trino InterpretedHashGenerator 从零开始，按分区键声明顺序合并。
    std::uint64_t hash = 0;
    for (const auto key : keys) {
        hash = 31 * hash + hash_value(columns.at(key), row);
    }
    return partition(hash, bucket_to_partition);
}

}
