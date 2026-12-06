#pragma once

#include "iceberg/split.hpp"

#include <bitset>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace xduckdb::protocol {

inline constexpr std::string_view trino_release = "484";
inline constexpr std::uint32_t max_output_partitions = 32;

struct IcebergSplit {
    std::uint64_t sequence;
    iceberg::Split file;
};

struct RemoteSplit {
    std::uint64_t sequence;
    std::string producer;
    std::uint16_t port;
    std::uint32_t buffer;
    std::string host = "127.0.0.1";
    bool tls = false;

    bool operator==(const RemoteSplit& other) const
    {
        return sequence == other.sequence && producer == other.producer && port == other.port &&
               buffer == other.buffer && host == other.host && tls == other.tls;
    }
};

using Split = std::variant<IcebergSplit, RemoteSplit>;

struct SplitAssignment {
    std::string plan_node;
    std::vector<Split> splits;
    bool no_more_splits;
};

struct TaskUpdate {
    std::optional<std::string> fragment;
    std::vector<SplitAssignment> assignments;
};

struct OutputBuffers {
    enum class Type { partitioned, arbitrary, broadcast };
    Type type;
    std::uint64_t version;
    bool finalized;
    std::bitset<max_output_partitions> consumers;
};

// 接收 Iceberg v2 Parquet 和 Direct Exchange split。无法落实的输入与访问合同直接报错。
TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id, bool static_s3 = false);
OutputBuffers decode_output_buffers(std::string_view json);

}
