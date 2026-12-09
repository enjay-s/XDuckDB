#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace xduckdb::iceberg {

enum class Comparison { equal, less, less_equal };
enum class ColumnType { bigint, varchar, integer, date, decimal, boolean };

struct ColumnProjection {
    std::int32_t field_id;
    ColumnType type;
    bool missing_is_null = false;
    std::uint8_t precision = 0;
    std::uint8_t scale = 0;
};

struct ColumnComparison {
    ColumnProjection left;
    ColumnProjection right;
    Comparison operation;
};

struct LikePredicate {
    ColumnProjection column;
    std::string pattern;
    std::optional<std::string> escape;
    bool negated;
};

}
