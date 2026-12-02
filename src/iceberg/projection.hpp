#pragma once

#include <cstdint>

namespace xduckdb::iceberg {

enum class Comparison { equal, less, less_equal };

struct BigintPredicate {
    std::int32_t left_field;
    std::int32_t right_field;
    Comparison operation;
};

}
