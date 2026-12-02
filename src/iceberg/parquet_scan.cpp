#include "iceberg/parquet_scan.hpp"

#include "duckdb.h"

#include <stdexcept>
#include <string_view>
#include <unordered_map>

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

std::unordered_map<std::int32_t, std::string> field_names(
    duckdb_connection connection, const std::string& path, const std::vector<std::int32_t>& ids)
{
    std::string filter;
    for (const auto id : ids) {
        if (id <= 0) {
            throw std::invalid_argument("Expected a positive Iceberg field ID");
        }
        if (!filter.empty()) {
            filter += ", ";
        }
        filter += std::to_string(id);
    }
    Result schema(connection,
        "SELECT field_id, name FROM parquet_schema(?) WHERE type = 'INT64' AND duckdb_type = 'BIGINT' "
        "AND coalesce(num_children, 0) = 0 AND field_id IN (" + filter + ")", path);
    std::unordered_map<std::int32_t, std::string> names;
    for (idx_t row = 0; row < duckdb_row_count(&schema.value); ++row) {
        const auto id = duckdb_value_int32(&schema.value, 0, row);
        const auto value = duckdb_value_string(&schema.value, 1, row);
        std::unique_ptr<char, decltype(&duckdb_free)> name(value.data, duckdb_free);
        if (!name || !names.emplace(id, quote_identifier({name.get(), value.size})).second) {
            throw std::invalid_argument("Parquet field ID must identify one scalar field");
        }
    }
    for (const auto id : ids) {
        if (names.count(id) == 0) {
            throw std::invalid_argument("Expected a physical INT64 and logical BIGINT Parquet field");
        }
    }
    return names;
}

const char* comparison_operator(Comparison operation)
{
    switch (operation) {
        case Comparison::equal: return "=";
        case Comparison::less: return "<";
        case Comparison::less_equal: return "<=";
    }
    throw std::invalid_argument("Unknown Iceberg BIGINT comparison");
}

}

struct BigintScan::State {
    State(duckdb_connection connection, const std::string& sql, const std::string& path)
        : result(connection, sql, path, true) {}

    Result result;
};

BigintScan::BigintScan(duckdb_connection connection, const Split& split, const std::vector<std::int32_t>& field_ids,
                       std::optional<BigintPredicate> predicate)
{
    if (field_ids.empty() || field_ids.size() > protocol::max_bigint_channels ||
        split.path.empty() || split.path.find('\0') != std::string::npos ||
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
    auto ids_to_read = field_ids;
    if (predicate) {
        ids_to_read.push_back(predicate->left_field);
        ids_to_read.push_back(predicate->right_field);
    }
    const auto names = field_names(connection, split.path, ids_to_read);
    std::string columns;
    for (const auto id : field_ids) {
        if (!columns.empty()) {
            columns += ", ";
        }
        columns += names.at(id);
    }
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
    auto sql = "SELECT " + columns + " FROM read_parquet(?, hive_partitioning = false) "
               "WHERE file_row_group_number IN (" + ids + ")";
    if (predicate) {
        const auto& left = names.at(predicate->left_field);
        const auto& right = names.at(predicate->right_field);
        sql += " AND " + left + " " + comparison_operator(predicate->operation) + " " + right;
    }
    state_ = std::make_unique<State>(connection, sql, split.path);
    for (idx_t index = 0; index < field_ids.size(); ++index) {
        if (duckdb_column_type(&state_->result.value, index) != DUCKDB_TYPE_BIGINT) {
            throw std::invalid_argument("Expected a logical BIGINT Parquet field");
        }
    }
}

BigintScan::~BigintScan() = default;

std::optional<protocol::BigintPage> BigintScan::next()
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
    protocol::BigintPage output;
    try {
        const auto count = duckdb_data_chunk_get_column_count(chunk);
        output.resize(count);
        for (idx_t column = 0; column < count; ++column) {
            const auto vector = duckdb_data_chunk_get_vector(chunk, column);
            const auto* values = static_cast<const std::int64_t*>(duckdb_vector_get_data(vector));
            auto* validity = duckdb_vector_get_validity(vector);
            output[column].reserve(size);
            for (idx_t row = 0; row < size; ++row) {
                if (validity && !duckdb_validity_row_is_valid(validity, row)) {
                    output[column].emplace_back(std::nullopt);
                } else {
                    output[column].emplace_back(values[row]);
                }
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
    BigintScan scan(connection, split, {field_id});
    BigintRows output;
    while (auto chunk = scan.next()) {
        for (const auto& value : chunk->front()) {
            output.emplace_back(value);
        }
    }
    return output;
}

}
