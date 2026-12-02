#pragma once

#include "iceberg/split.hpp"

#include <memory>
#include <optional>

struct _duckdb_connection;

namespace xduckdb::iceberg {

using BigintRows = std::vector<std::optional<std::int64_t>>;

class BigintScan {
public:
    BigintScan(_duckdb_connection* connection, const Split& split, std::int32_t field_id);
    ~BigintScan();
    std::optional<BigintRows> next();

private:
    struct State;
    std::unique_ptr<State> state_;
};

// 组件入口使用一个已打开的 DuckDB 连接。可空 BIGINT 投影用于验证分片与字段 ID 合同。
BigintRows scan_bigint(
    _duckdb_connection* connection, const Split& split, std::int32_t field_id);

}
