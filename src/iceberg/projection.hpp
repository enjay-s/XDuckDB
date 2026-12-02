#pragma once

#include <cstdint>

namespace xduckdb::iceberg {

enum class Comparison { equal, less, less_equal };
enum class ColumnType { bigint, varchar };

struct ColumnProjection {
    std::int32_t field_id;
    ColumnType type;
};

struct BigintPredicate {
    std::int32_t left_field;
    std::int32_t right_field;
    Comparison operation;
};

}
