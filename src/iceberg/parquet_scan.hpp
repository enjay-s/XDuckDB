#pragma once

#include "iceberg/split.hpp"

#include <optional>

struct _duckdb_connection;

namespace xduckdb::iceberg {

// 组件入口使用一个已打开的 DuckDB 连接。可空 BIGINT 投影用于验证分片与字段 ID 合同。
std::vector<std::optional<std::int64_t>> scan_bigint(
    _duckdb_connection* connection, const Split& split, std::int32_t field_id);

}
