#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace xduckdb::iceberg {

// 可下推比较语义；EQUAL/LESS/LESS_EQUAL 与 ScanDomain 区间边界共同决定 Parquet 裁剪。
enum class Comparison { equal, less, less_equal };
// Iceberg 物理列在 Worker 内部的执行类型，不等同于 Trino 逻辑类型或 Parquet 物理编码。
enum class ColumnType { bigint, varchar, integer, date, decimal, boolean };

// Iceberg 列的扫描合同：field_id 绑定 split schema，逻辑类型决定 Parquet 和表达式语义。
// missing_is_null 表示旧文件缺少该字段时按可空列补 NULL；precision/scale 仅 DECIMAL 使用。
struct ColumnProjection {
    std::int32_t field_id;
    ColumnType type;
    bool missing_is_null = false;
    std::uint8_t precision = 0;
    std::uint8_t scale = 0;
};

// 可下推到 Parquet 读取的单列比较。left 通常是扫描列，right 是常量绑定结果。
struct ColumnComparison {
    ColumnProjection left;
    ColumnProjection right;
    Comparison operation;
};

// Trino LIKE 谓词。pattern/escape 已由计划绑定层校验，negated 保留 NOT LIKE 语义。
struct LikePredicate {
    ColumnProjection column;
    std::string pattern;
    std::optional<std::string> escape;
    bool negated;
};

}
