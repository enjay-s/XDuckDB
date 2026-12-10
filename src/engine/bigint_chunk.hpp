#pragma once

#include "duckdb.h"
#include "protocol/bigint_page.hpp"

namespace xduckdb::engine {

// DuckDB C API chunk 句柄的 RAII 包装；禁止复制，析构时释放 DuckDB 分配。
// 该类型只负责句柄所有权，不持有 chunk 之外的查询状态，也不允许跨 DuckDB 连接转移。
struct DataChunk {
    duckdb_data_chunk handle = nullptr;
    ~DataChunk() { duckdb_destroy_data_chunk(&handle); }
    DataChunk() = default;
    explicit DataChunk(duckdb_data_chunk chunk) : handle(chunk) {}
    DataChunk(const DataChunk&) = delete;
    DataChunk& operator=(const DataChunk&) = delete;
};

// 将一个 DuckDB chunk 的 BIGINT 列复制为协议页。
// NULL validity 转为 std::nullopt；返回值拥有独立内存，可在 chunk 销毁后继续使用。
inline protocol::BigintPage read_bigint_chunk(duckdb_data_chunk chunk)
{
    const auto count = duckdb_data_chunk_get_size(chunk);
    protocol::BigintPage page(duckdb_data_chunk_get_column_count(chunk));
    for (idx_t channel = 0; channel < page.size(); ++channel) {
        const auto vector = duckdb_data_chunk_get_vector(chunk, channel);
        const auto* values = static_cast<const std::int64_t*>(duckdb_vector_get_data(vector));
        auto* validity = duckdb_vector_get_validity(vector);
        auto& column = page[channel];
        column.reserve(count);
        for (idx_t row = 0; row < count; ++row) {
            if (validity && !duckdb_validity_row_is_valid(validity, row)) {
                column.emplace_back(std::nullopt);
            } else {
                column.emplace_back(values[row]);
            }
        }
    }
    return page;
}

}
