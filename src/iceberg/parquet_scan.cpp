#include "iceberg/parquet_scan.hpp"

#include "duckdb.h"

#include <stdexcept>
#include <string_view>

namespace xduckdb::iceberg {
namespace {

class Result {
public:
    Result(duckdb_connection connection, const std::string& sql, const std::string& path)
    {
        duckdb_prepared_statement prepared = nullptr;
        if (duckdb_prepare(connection, sql.c_str(), &prepared) != DuckDBSuccess) {
            duckdb_destroy_prepare(&prepared);
            throw std::runtime_error("Could not prepare DuckDB Parquet query");
        }
        const auto bound = duckdb_bind_varchar_length(prepared, 1, path.data(), path.size());
        const auto executed = bound == DuckDBSuccess
            ? duckdb_execute_prepared(prepared, &value)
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

std::vector<std::optional<std::int64_t>> scan_bigint(
    duckdb_connection connection, const Split& split, std::int32_t field_id)
{
    if (field_id <= 0 || split.path.empty() || split.path.find('\0') != std::string::npos ||
        split.path.find_first_of("*?[") != std::string::npos) {
        throw std::invalid_argument("Expected an Iceberg field ID and one exact Parquet path");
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
        return {};
    }

    std::string ids = std::to_string(selected.front());
    for (std::size_t i = 1; i < selected.size(); ++i) {
        ids += ", " + std::to_string(selected[i]);
    }
    Result rows(connection,
        "SELECT " + column + " FROM read_parquet(?, hive_partitioning = false) "
        "WHERE file_row_group_number IN (" + ids + ")",
        split.path);
    if (duckdb_column_type(&rows.value, 0) != DUCKDB_TYPE_BIGINT) {
        throw std::invalid_argument("Expected a logical BIGINT Parquet field");
    }
    std::vector<std::optional<std::int64_t>> output;
    for (idx_t row = 0; row < duckdb_row_count(&rows.value); ++row) {
        if (duckdb_value_is_null(&rows.value, 0, row)) {
            output.emplace_back(std::nullopt);
        } else {
            output.emplace_back(duckdb_value_int64(&rows.value, 0, row));
        }
    }
    return output;
}

}
