#pragma once

#include "iceberg/split.hpp"
#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

#include <memory>
#include <optional>
#include <unordered_map>

struct _duckdb_connection;

namespace xduckdb::iceberg {

using BigintRows = std::vector<std::optional<std::int64_t>>;

struct EncodedProjection {
    std::string bytes;
    std::size_t rows;
};

class ParquetScan {
public:
    ParquetScan(_duckdb_connection* connection, const Split& split, const std::vector<ColumnProjection>& columns,
                std::optional<BigintPredicate> predicate = {},
                const std::unordered_map<std::int32_t, protocol::Scalar>& partitions = {});
    ~ParquetScan();
    std::optional<protocol::BigintPage> next();
    std::optional<EncodedProjection> next_projection(std::size_t byte_limit);

private:
    struct State;
    std::unique_ptr<State> state_;
};

// 组件入口使用一个已打开的 DuckDB 连接。可空 BIGINT 投影用于验证分片与字段 ID 合同。
BigintRows scan_bigint(
    _duckdb_connection* connection, const Split& split, std::int32_t field_id);

}
