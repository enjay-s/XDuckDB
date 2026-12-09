// Iceberg split 与 Parquet row group 边界选择，保证读取范围不越过 split 文件区间。

#include "iceberg/split.hpp"

#include <stdexcept>

namespace xduckdb::iceberg {

// 根据 split 的半开字节区间选择相交 row group，并校验偏移单调和 split 边界。
std::vector<std::uint64_t> select_row_groups(
    const Split& split, const std::vector<RowGroup>& row_groups)
{
    if (split.path.empty() || split.start > split.file_size ||
        split.length > split.file_size - split.start) {
        throw std::invalid_argument("Invalid Iceberg split bounds");
    }

    const auto end = split.start + split.length;
    std::vector<std::uint64_t> selected;
    for (std::size_t i = 0; i < row_groups.size(); ++i) {
        const auto& group = row_groups[i];
        if (group.index != i || group.start >= split.file_size ||
            (i > 0 && group.start <= row_groups[i - 1].start)) {
            throw std::invalid_argument("Invalid Parquet row group offsets");
        }
        if (group.start >= split.start && group.start < end) {
            selected.push_back(group.index);
        }
    }
    return selected;
}

}
