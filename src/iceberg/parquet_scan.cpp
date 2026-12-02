#include "iceberg/parquet_scan.hpp"

#include "duckdb.h"

#include <stdexcept>
#include <string_view>

namespace xduckdb::iceberg {
namespace {

class Result {
public:
    Result(duckdb_connection connection, const std::string& sql, const std::string& path, bool stream = false)
    {
        duckdb_prepared_statement prepared = nullptr;
        if (duckdb_prepare(connection, sql.c_str(), &prepared) != DuckDBSuccess) {
            duckdb_destroy_prepare(&prepared);
            throw std::runtime_error("Could not prepare DuckDB Parquet query");
        }
        const auto bound = duckdb_bind_varchar_length(prepared, 1, path.data(), path.size());
        const auto executed = bound == DuckDBSuccess
            ? (stream ? duckdb_execute_prepared_streaming(prepared, &value)
                      : duckdb_execute_prepared(prepared, &value))
            : DuckDBError;
        duckdb_destroy_prepare(&prepared);
        if (executed != DuckDBSuccess) {
            duckdb_destroy_result(&value);
            throw std::runtime_error("Could not execute DuckDB Parquet query");
        }
    }

    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;
    ~Result() { duckdb_destroy_result(&value); }

    duckdb_result value{};
};

std::string quote_identifier(std::string_view name)
{
    std::string quoted = "\"";
    for (const auto character : name) {
        if (character == '"') {
            quoted += '"';
        }
        quoted += character;
    }
    return quoted + '"';
}

std::string field_name(duckdb_connection connection, const std::string& path, std::int32_t id)
{
    Result schema(connection,
        "SELECT name, type, coalesce(num_children, 0) FROM parquet_schema(?) WHERE field_id = " +
            std::to_string(id),
        path);
    if (duckdb_row_count(&schema.value) != 1 ||
        duckdb_value_int64(&schema.value, 2, 0) != 0) {
        throw std::invalid_argument("Parquet field ID must identify one scalar field");
    }
    const auto type = duckdb_value_string(&schema.value, 1, 0);
    const bool bigint = type.data && std::string_view(type.data, type.size) == "INT64";
    duckdb_free(type.data);
    if (!bigint) {
        throw std::invalid_argument("Expected a physical INT64 Parquet field");
    }
    const auto name = duckdb_value_string(&schema.value, 0, 0);
    if (name.data == nullptr) {
        throw std::invalid_argument("Parquet field has no name");
    }
    std::string quoted = quote_identifier({name.data, name.size});
    duckdb_free(name.data);
    return quoted;
}

}

struct BigintScan::State {
    State(duckdb_connection connection, const std::string& sql, const std::string& path)
        : result(connection, sql, path, true) {}

    Result result;
};

BigintScan::BigintScan(duckdb_connection connection, const Split& split, std::int32_t field_id)
{
    if (field_id <= 0 || split.path.empty() || split.path.find('\0') != std::string::npos ||
        split.path.find_first_of("*?[") != std::string::npos) {
        throw std::invalid_argument("Expected an Iceberg field ID and one exact Parquet path");
    }
    if (split.path.compare(0, 5, "s3://") == 0) {
        Result metadata(connection, "SELECT file_size_bytes FROM parquet_file_metadata(?)", split.path);
        if (duckdb_row_count(&metadata.value) != 1 ||
            duckdb_value_is_null(&metadata.value, 0, 0) ||
            duckdb_value_uint64(&metadata.value, 0, 0) != split.file_size) {
            throw std::invalid_argument("S3 Parquet file size differs from the Iceberg split");
        }
    }
    const auto column = field_name(connection, split.path, field_id);
    Result footer(connection,
        "SELECT row_group_id, least(data_page_offset, "
        "CASE WHEN dictionary_page_offset > 0 THEN dictionary_page_offset END) "
        "FROM parquet_metadata(?) WHERE column_id = 0 ORDER BY row_group_id",
        split.path);
    std::vector<RowGroup> groups;
    for (idx_t row = 0; row < duckdb_row_count(&footer.value); ++row) {
        if (duckdb_value_is_null(&footer.value, 1, row)) {
            throw std::invalid_argument("Parquet row group does not have a page offset");
        }
        groups.push_back({duckdb_value_uint64(&footer.value, 0, row),
                          duckdb_value_uint64(&footer.value, 1, row)});
    }
    const auto selected = select_row_groups(split, groups);
    if (selected.empty()) {
        return;
    }

    std::string ids = std::to_string(selected.front());
    for (std::size_t i = 1; i < selected.size(); ++i) {
        ids += ", " + std::to_string(selected[i]);
    }
    state_ = std::make_unique<State>(connection,
        "SELECT " + column + " FROM read_parquet(?, hive_partitioning = false) "
        "WHERE file_row_group_number IN (" + ids + ")",
        split.path);
    if (duckdb_column_type(&state_->result.value, 0) != DUCKDB_TYPE_BIGINT) {
        throw std::invalid_argument("Expected a logical BIGINT Parquet field");
    }
}

BigintScan::~BigintScan() = default;

std::optional<BigintRows> BigintScan::next()
{
    if (!state_) {
        return std::nullopt;
    }
    auto chunk = duckdb_fetch_chunk(state_->result.value);
    if (!chunk) {
        if (duckdb_result_error(&state_->result.value)) {
            throw std::runtime_error("DuckDB Parquet scan failed while fetching a chunk");
        }
        state_.reset();
        return std::nullopt;
    }
    const auto size = duckdb_data_chunk_get_size(chunk);
    const auto vector = duckdb_data_chunk_get_vector(chunk, 0);
    const auto* values = static_cast<const std::int64_t*>(duckdb_vector_get_data(vector));
    auto* validity = duckdb_vector_get_validity(vector);
    BigintRows output;
    try {
        output.reserve(size);
        for (idx_t row = 0; row < size; ++row) {
            if (validity && !duckdb_validity_row_is_valid(validity, row)) {
                output.emplace_back(std::nullopt);
            } else {
                output.emplace_back(values[row]);
            }
        }
    } catch (...) {
        duckdb_destroy_data_chunk(&chunk);
        throw;
    }
    duckdb_destroy_data_chunk(&chunk);
    return output;
}

BigintRows scan_bigint(duckdb_connection connection, const Split& split, std::int32_t field_id)
{
    BigintScan scan(connection, split, field_id);
    BigintRows output;
    while (auto chunk = scan.next()) {
        for (const auto& value : *chunk) {
            output.emplace_back(value);
        }
    }
    return output;
}

}
