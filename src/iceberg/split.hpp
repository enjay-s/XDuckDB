#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xduckdb::iceberg {

struct PositionDelete {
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

struct Split {
    std::string path;
    std::uint64_t start;
    std::uint64_t length;
    std::uint64_t file_size;
    std::vector<PositionDelete> position_deletes;
    std::uint64_t record_count = 0;
    // 删除文件中的路径按原始字节匹配，读取文件用经过授权的实际路径。
    std::string data_location;
    std::optional<std::uint32_t> spec_id;
    std::vector<std::string> partition_blocks;
};

struct RowGroup {
    std::uint64_t index;
    std::uint64_t start;
};

// 选择起始偏移落在 [start, start + length) 的行组。校验 split 边界、
// 行组序号和偏移排序，使相邻 split 可按相同规则拼接。
std::vector<std::uint64_t> select_row_groups(
    const Split& split, const std::vector<RowGroup>& row_groups);

}
