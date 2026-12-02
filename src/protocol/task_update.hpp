#pragma once

#include "iceberg/split.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace xduckdb::protocol {

inline constexpr std::string_view trino_release = "484";

struct IcebergSplit {
    std::uint64_t sequence;
    iceberg::Split file;
};

struct SplitAssignment {
    std::string plan_node;
    std::vector<IcebergSplit> splits;
    bool no_more_splits;
};

struct TaskUpdate {
    std::optional<std::string> fragment;
    std::vector<SplitAssignment> assignments;
};

struct BigintScanPlan {
    std::string source;
    std::int32_t field_id;
};

// 当前接受追加表的 Parquet split。无法落实的输入与访问合同直接报错。
TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id);
BigintScanPlan decode_bigint_scan_plan(std::string_view fragment, std::string_view catalog_id);
std::uint64_t require_single_output_buffer(std::string_view json);

}
