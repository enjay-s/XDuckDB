#pragma once

#include "duckdb.h"
#include "iceberg/parquet_scan.hpp"

#include <string_view>

namespace xduckdb::iceberg {

// 按原始字节编码受控 BLOB 字面量，支持引号、零字节和空串。
std::string binary_literal(std::string_view value);

// 可嵌入 DuckDB SQL 的 Parquet 查询片段。select 是投影表达式，suffix 包含文件和删除约束。
// 两个字段都由绑定层生成并复制；调用方不得把未校验的外部字符串直接拼入 SQL。
struct ParquetQuery {
    std::string select;
    std::string suffix;
    // 扫描过滤后仅物化 Join 所需列。空向量沿用原投影，允许输出通道重排或重复。
    std::vector<std::size_t> output_channels{};
};

// 准备绑定好文件、位置删除和分区参数的 Parquet 查询。
// 无匹配行组时返回空句柄；返回的 prepared statement 由调用方销毁并只在该连接上使用。
duckdb_prepared_statement prepare_parquet_query(
    duckdb_connection connection, const Split& split, const std::vector<ColumnProjection>& columns,
    const std::optional<ColumnComparison>& predicate, const std::unordered_map<std::int32_t, protocol::Scalar>& partitions,
    const std::optional<LikePredicate>& like, const ParquetQuery* pipeline = nullptr,
    ParquetInputMetrics* metrics = nullptr, const Split* peer = nullptr);

}
