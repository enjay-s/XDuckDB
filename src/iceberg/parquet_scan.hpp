#pragma once

#include "iceberg/split.hpp"
#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

#include <memory>
#include <optional>
#include <unordered_map>

struct _duckdb_connection;

namespace xduckdb::iceberg {

struct ParquetQuery;

using BigintRows = std::vector<std::optional<std::int64_t>>;

// 已编码为连续字节的投影批次，rows 是该批次的公共行数。
struct EncodedProjection {
    std::string bytes;
    std::size_t rows;
};

// 一个 Parquet split 在本次扫描中可由 footer 权威确定的物理输入口径。
// bytes 只统计选中 row group 中实际投影和谓词所需列的压缩列块；read_ns 累计
// DuckDB 扫描取 chunk 或聚合 pipeline 推进的墙钟耗时，是有限 Worker 侧读取口径，
// 不等同于 Trino DataSource 系统调用计时。
struct ParquetInputMetrics {
    std::uint64_t compressed_bytes = 0;
    std::uint64_t selected_rows = 0;
    std::uint64_t read_ns = 0;
    // 普通 ParquetScan 实际返回给 Source 的 Page 逻辑载荷与位置数。
    // 聚合下推和远端 Exchange 不填充这两个字段，避免把算子输出误报为 Source 输入。
    std::uint64_t processed_bytes = 0;
    std::uint64_t processed_rows = 0;
};

// DuckDB 原生投影列的批次表示；变长列可能只是指向当前 chunk 或扫描缓冲的视图。
struct ProjectedRows {
    std::vector<protocol::ProjectionColumn> columns;
    std::size_t count;
};

// 本地无分区、无位置删除的 split 可独立校验后并行读取。
bool can_pair_scan(const Split& split);

// 有界 Parquet 扫描器，串行交付批次，至多合并两个已就绪的无序输入。
class ParquetScan {
public:
    // 打开一个 split 的 Parquet 行组并按列投影、谓词、分区值和 LIKE 约束构造扫描。
    // filter 只接受绑定层生成的过滤查询，构造期间使用，不保留指针。
    // connection 必须在扫描对象生命周期内有效；调用方负责串行使用该连接。
    ParquetScan(_duckdb_connection* connection, const Split& split, const std::vector<ColumnProjection>& columns,
                std::optional<ColumnComparison> predicate = {},
                const std::unordered_map<std::int32_t, protocol::Scalar>& partitions = {},
                const std::optional<LikePredicate>& like = {}, const ParquetQuery* filter = nullptr,
                const Split* peer = nullptr);
    // 关闭 Parquet 扫描并释放 DuckDB 读取状态；调用方必须保证没有批次仍被使用。
    ~ParquetScan();
    // 读取下一批 BIGINT 列。返回 nullopt 表示 split 已读完。
    // 该接口保留早期单 BIGINT 扫描合同；复杂投影应使用 next_columns()/next_projection()。
    std::optional<protocol::BigintPage> next();
    // VARCHAR 视图在下一次读取或销毁 ParquetScan 前有效。
    // byte_limit 限制本次投影编码的逻辑字节，用于和 HTTP 响应上限对齐。
    std::optional<ProjectedRows> next_columns(std::size_t byte_limit);
    // 读取并编码一个投影批次；EncodedProjection.bytes 可直接进入 Trino Page 封装。
    std::optional<EncodedProjection> next_projection(std::size_t byte_limit);
    // 返回构造扫描时选定 row group 和列的物理输入指标；空 split 也返回零值。
    ParquetInputMetrics input_metrics() const;

private:
    // State 隐藏 DuckDB reader、删除位置索引和批次缓冲等实现细节。
    struct State;
    std::unique_ptr<State> state_;
    ParquetInputMetrics input_metrics_;
};

// 组件入口使用一个已打开的 DuckDB 连接。可空 BIGINT 投影用于验证分片与字段 ID 合同。
BigintRows scan_bigint(
    _duckdb_connection* connection, const Split& split, std::int32_t field_id);

}
