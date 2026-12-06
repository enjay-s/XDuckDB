#pragma once

#include "duckdb.h"
#include "iceberg/parquet_scan.hpp"

namespace xduckdb::iceberg {

struct ParquetQuery {
    std::string select;
    std::string suffix;
};

// 返回绑定好文件和位置删除参数的语句。无匹配行组时返回空句柄。
duckdb_prepared_statement prepare_parquet_query(
    duckdb_connection connection, const Split& split, const std::vector<ColumnProjection>& columns,
    const std::optional<ColumnComparison>& predicate, const std::unordered_map<std::int32_t, protocol::Scalar>& partitions,
    const std::optional<LikePredicate>& like, const ParquetQuery* pipeline = nullptr);

}
