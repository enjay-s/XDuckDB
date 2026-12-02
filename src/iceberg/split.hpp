#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xduckdb::iceberg {

struct Split {
    std::string path;
    std::uint64_t start;
    std::uint64_t length;
    std::uint64_t file_size;
};

struct RowGroup {
    std::uint64_t index;
    std::uint64_t start;
};

std::vector<std::uint64_t> select_row_groups(
    const Split& split, const std::vector<RowGroup>& row_groups);

}
