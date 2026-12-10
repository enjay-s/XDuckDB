#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xduckdb::iceberg {

// 位置删除文件的 Iceberg 路径、规模和记录数，用于定位删除数据而不是直接作为读取路径。
struct PositionDelete {
    // 删除文件所在的 Iceberg 路径，不直接作为本地读取路径。
    std::string path;
    std::uint64_t file_size;
    std::uint64_t record_count;

    bool operator==(const PositionDelete& other) const
    {
        return path == other.path && file_size == other.file_size && record_count == other.record_count;
    }
};

inline constexpr std::uint64_t max_position_delete_rows = 262144;
inline constexpr std::size_t max_position_delete_files = 64;

// 一个 Iceberg split 的半开字节范围、删除文件、分区 Block 和数据文件身份。
struct Split {
    std::string path;
    // [start, start + length) 是该 split 可读取的半开字节区间。
    std::uint64_t start;
    std::uint64_t length;
    std::uint64_t file_size;
    // 适用于 data_location 的位置删除；读取时还必须校验删除文件授权和记录边界。
    std::vector<PositionDelete> position_deletes;
    std::uint64_t record_count = 0;
    // 删除文件中的路径按原始字节匹配，读取文件用经过授权的实际路径。
    std::string data_location;
    std::optional<std::uint32_t> spec_id;
    std::vector<std::string> partition_blocks;
};

// Parquet RowGroup 的文件内序号和起始偏移，用于按 split 范围裁剪行组。
struct RowGroup {
    std::uint64_t index;
    // RowGroup 在 Parquet 文件中的起始字节偏移。
    std::uint64_t start;
};

// 选择起始偏移落在 [start, start + length) 的行组。校验 split 边界、
// 行组序号和偏移排序，使相邻 split 可按相同规则拼接。
// 行组必须按文件顺序排列且 index 唯一；越界 split 或重叠偏移会抛错。
std::vector<std::uint64_t> select_row_groups(
    const Split& split, const std::vector<RowGroup>& row_groups);

}
