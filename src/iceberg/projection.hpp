#pragma once

#include <cstdint>

namespace xduckdb::iceberg {

enum class Comparison { equal, less, less_equal };
enum class ColumnType { bigint, varchar };

struct ColumnProjection {
    std::int32_t field_id;
    ColumnType type;
    bool missing_is_null = false;
};

struct BigintPredicate {
    ColumnProjection left;
    ColumnProjection right;
    Comparison operation;
};

}
