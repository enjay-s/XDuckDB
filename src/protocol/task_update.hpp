#pragma once

#include "iceberg/split.hpp"
#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>
#include <unordered_map>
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

struct JoinInput {
    std::string node;
    std::string fragment;
    std::size_t width;
    std::size_t key;
};

struct BigintJoinPlan {
    JoinInput left;
    JoinInput right;
    // 输出通道依次指向拼接后的左右输入。
    std::vector<std::size_t> projection;
};

struct BigintScanPlan {
    enum class Operation { scan, partial_sum, final_sum, partial_distinct, final_distinct, partial_group_sum, final_group_sum, join };
    std::string source;
    std::vector<iceberg::ColumnProjection> columns;
    Operation operation = Operation::scan;
    std::string remote_fragment;
    std::vector<std::uint32_t> buckets;
    std::optional<iceberg::BigintPredicate> predicate;
    std::size_t hash_channel = 0;
    std::optional<BigintJoinPlan> join;
    bool varchar_projection = false;
    std::unordered_map<std::uint32_t, std::vector<iceberg::ColumnProjection>> partition_specs;
    std::unordered_map<std::int32_t, Scalar> partition_constraints;
};

using PartitionValues = std::unordered_map<std::int32_t, Scalar>;
PartitionValues bind_partition_values(const BigintScanPlan& plan, const iceberg::Split& split);

struct OutputBuffers {
    std::uint64_t version;
    std::uint32_t count;
};

// 当前接受追加表的 Parquet split。无法落实的输入与访问合同直接报错。
TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id, bool static_s3 = false);
BigintScanPlan decode_bigint_scan_plan(std::string_view fragment, std::string_view catalog_id);
OutputBuffers decode_output_buffers(std::string_view json);

}
