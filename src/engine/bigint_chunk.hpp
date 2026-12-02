#pragma once

#include "duckdb.h"
#include "protocol/bigint_page.hpp"

namespace xduckdb::engine {

struct DataChunk {
    duckdb_data_chunk handle = nullptr;
    ~DataChunk() { duckdb_destroy_data_chunk(&handle); }
    DataChunk() = default;
    explicit DataChunk(duckdb_data_chunk chunk) : handle(chunk) {}
    DataChunk(const DataChunk&) = delete;
    DataChunk& operator=(const DataChunk&) = delete;
};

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
