#include "iceberg/parquet_scan.hpp"

#include "engine/bigint_chunk.hpp"

#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace xduckdb::iceberg {
namespace {

class Result {
public:
    Result(duckdb_connection connection, const std::string& sql, const std::string& path, bool stream = false,
           duckdb_value positions = nullptr)
    {
        duckdb_prepared_statement prepared = nullptr;
        if (duckdb_prepare(connection, sql.c_str(), &prepared) != DuckDBSuccess) {
            duckdb_destroy_prepare(&prepared);
            throw std::runtime_error("Could not prepare DuckDB Parquet query");
        }
        const auto bound = duckdb_bind_varchar_length(prepared, 1, path.data(), path.size());
        const auto executed = bound == DuckDBSuccess &&
                (!positions || duckdb_bind_value(prepared, 2, positions) == DuckDBSuccess)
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
    duckdb_connection connection, const std::string& path, const std::vector<ColumnProjection>& columns)
{
    std::string filter;
    std::unordered_map<std::int32_t, ColumnType> requested;
    for (const auto& [id, type] : columns) {
        if (id <= 0) {
            throw std::invalid_argument("Expected a positive Iceberg field ID");
        }
        const auto [entry, added] = requested.emplace(id, type);
        if (!added && entry->second != type) {
            throw std::invalid_argument("Iceberg field ID has conflicting projection types");
        }
        if (!filter.empty()) {
            filter += ", ";
        }
        filter += std::to_string(id);
    }
    Result schema(connection,
        "SELECT field_id, name, duckdb_type = 'VARCHAR' FROM parquet_schema(?) WHERE coalesce(num_children, 0) = 0 "
        "AND ((type = 'INT64' AND duckdb_type = 'BIGINT') OR (type = 'BYTE_ARRAY' AND duckdb_type = 'VARCHAR')) "
        "AND field_id IN (" + filter + ")", path);
    std::unordered_map<std::int32_t, std::string> names;
    for (idx_t row = 0; row < duckdb_row_count(&schema.value); ++row) {
        const auto id = duckdb_value_int32(&schema.value, 0, row);
        const auto value = duckdb_value_string(&schema.value, 1, row);
        std::unique_ptr<char, decltype(&duckdb_free)> name(value.data, duckdb_free);
        const auto type = duckdb_value_boolean(&schema.value, 2, row) ? ColumnType::varchar : ColumnType::bigint;
        if (requested.at(id) != type || !name || !names.emplace(id, quote_identifier({name.get(), value.size})).second) {
            throw std::invalid_argument("Parquet field ID must identify one scalar field");
        }
    }
    if (names.size() != requested.size()) {
        throw std::invalid_argument("Expected a scalar BIGINT or VARCHAR Parquet field");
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

struct ParquetScan::State {
    State(duckdb_connection connection, const std::string& sql, const std::string& path,
          const std::vector<ColumnProjection>& projection, duckdb_value positions)
        : result(connection, sql, path, true, positions), columns(projection) {}

    Result result;
    std::vector<ColumnProjection> columns;
    engine::DataChunk projection_chunk;
    idx_t next_row = 0;
};

namespace {

std::uint64_t parquet_record_count(duckdb_connection connection, const std::string& path, std::uint64_t size)
{
    Result metadata(connection, "SELECT file_size_bytes, num_rows FROM parquet_file_metadata(?)", path);
    if (duckdb_row_count(&metadata.value) != 1 ||
        duckdb_value_is_null(&metadata.value, 0, 0) ||
        duckdb_value_uint64(&metadata.value, 0, 0) != size ||
        duckdb_value_is_null(&metadata.value, 1, 0) ||
        duckdb_value_int64(&metadata.value, 1, 0) < 0) {
        throw std::invalid_argument("Parquet file metadata differs from the Iceberg split");
    }
    return duckdb_value_uint64(&metadata.value, 1, 0);
}

struct DeletePositions {
    duckdb_value list = nullptr;
    ~DeletePositions() { duckdb_destroy_value(&list); }

    void load(duckdb_connection connection, const Split& split)
    {
        // Iceberg MetadataColumns.DELETE_FILE_PATH 和 DELETE_FILE_POS。
        const std::vector<ColumnProjection> fields{{2147483546, ColumnType::varchar}, {2147483545, ColumnType::bigint}};
        std::unordered_set<std::int64_t> deleted;
        for (const auto& file : split.position_deletes) {
            if (file.path.empty() || file.path.find('\0') != std::string::npos ||
                file.path.find_first_of("*?[") != std::string::npos) {
                throw std::invalid_argument("Expected one exact Parquet position delete path");
            }
            if (parquet_record_count(connection, file.path, file.file_size) != file.record_count) {
                throw std::invalid_argument("Iceberg position delete record count differs from the Parquet footer");
            }
            const auto names = field_names(connection, file.path, fields);
            Result rows(connection, "SELECT " + names.at(fields[0].field_id) + ", " + names.at(fields[1].field_id) +
                        " FROM read_parquet(?, hive_partitioning = false)", file.path, true);
            std::uint64_t seen = 0;
            for (;;) {
                const engine::DataChunk chunk{duckdb_fetch_chunk(rows.value)};
                if (!chunk.handle) {
                    break;
                }
                const auto path_vector = duckdb_data_chunk_get_vector(chunk.handle, 0);
                const auto position_vector = duckdb_data_chunk_get_vector(chunk.handle, 1);
                auto* paths = static_cast<duckdb_string_t*>(duckdb_vector_get_data(path_vector));
                const auto* positions = static_cast<const std::int64_t*>(duckdb_vector_get_data(position_vector));
                auto* path_validity = duckdb_vector_get_validity(path_vector);
                auto* position_validity = duckdb_vector_get_validity(position_vector);
                const auto count = duckdb_data_chunk_get_size(chunk.handle);
                if (count > file.record_count - seen) {
                    throw std::invalid_argument("Iceberg position delete scan exceeds its declared row count");
                }
                seen += count;
                for (idx_t row = 0; row < count; ++row) {
                    if ((path_validity && !duckdb_validity_row_is_valid(path_validity, row)) ||
                        (position_validity && !duckdb_validity_row_is_valid(position_validity, row)) || positions[row] < 0) {
                        throw std::invalid_argument("Invalid Iceberg position delete row");
                    }
                    const std::string_view path(duckdb_string_t_data(&paths[row]), duckdb_string_t_length(paths[row]));
                    if (path == split.data_location) {
                        if (static_cast<std::uint64_t>(positions[row]) >= split.record_count) {
                            throw std::invalid_argument("Iceberg position delete exceeds the data file row count");
                        }
                        deleted.insert(positions[row]);
                    }
                }
            }
            if (duckdb_result_error(&rows.value) || seen != file.record_count) {
                throw std::runtime_error("Iceberg position delete scan did not read all declared rows");
            }
        }
        if (deleted.empty()) {
            return;
        }
        std::vector<duckdb_value> values;
        values.reserve(deleted.size());
        for (const auto position : deleted) {
            values.push_back(duckdb_create_int64(position));
        }
        auto type = duckdb_create_logical_type(DUCKDB_TYPE_BIGINT);
        list = duckdb_create_list_value(type, values.data(), values.size());
        duckdb_destroy_logical_type(&type);
        for (auto& value : values) {
            duckdb_destroy_value(&value);
        }
        if (!list) {
            throw std::runtime_error("Could not bind Iceberg delete positions to DuckDB");
        }
    }
};

}

ParquetScan::ParquetScan(duckdb_connection connection, const Split& split, const std::vector<ColumnProjection>& projection,
                         std::optional<BigintPredicate> predicate)
{
    if (projection.empty() || projection.size() > protocol::max_bigint_channels ||
        split.path.empty() || split.path.find('\0') != std::string::npos ||
        split.path.find_first_of("*?[") != std::string::npos) {
        throw std::invalid_argument("Expected an Iceberg field ID and one exact Parquet path");
    }
    const bool has_deletes = !split.position_deletes.empty();
    if (has_deletes || split.path.compare(0, 5, "s3://") == 0) {
        const auto records = parquet_record_count(connection, split.path, split.file_size);
        if (has_deletes && (split.data_location.empty() || records != split.record_count)) {
            throw std::invalid_argument("Parquet data row count differs from the Iceberg split");
        }
    }
    auto ids_to_read = projection;
    if (predicate) {
        ids_to_read.push_back({predicate->left_field, ColumnType::bigint});
        ids_to_read.push_back({predicate->right_field, ColumnType::bigint});
    }
    const auto names = field_names(connection, split.path, ids_to_read);
    std::string columns;
    for (const auto& field : projection) {
        if (!columns.empty()) {
            columns += ", ";
        }
        columns += names.at(field.field_id);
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
    DeletePositions positions;
    if (has_deletes) {
        // 物理列可以与虚拟列同名。先拒绝歧义，避免按业务列值误删行。
        Result collision(connection,
            "SELECT 1 FROM parquet_schema(?) WHERE lower(name) IN ('file_row_number', 'file_row_group_number') LIMIT 1",
            split.path);
        if (duckdb_row_count(&collision.value) != 0) {
            throw std::invalid_argument("Parquet column conflicts with a virtual row-number or row-group column");
        }
        positions.load(connection, split);
        if (positions.list) {
            sql += " AND file_row_number NOT IN (SELECT unnest(?::BIGINT[]))";
        }
    }
    state_ = std::make_unique<State>(connection, sql, split.path, projection, positions.list);
    for (idx_t index = 0; index < projection.size(); ++index) {
        const auto expected = projection[index].type == ColumnType::bigint ? DUCKDB_TYPE_BIGINT : DUCKDB_TYPE_VARCHAR;
        if (duckdb_column_type(&state_->result.value, index) != expected) {
            throw std::invalid_argument("Parquet field type differs from the Trino projection");
        }
    }
}

ParquetScan::~ParquetScan() = default;

std::optional<protocol::BigintPage> ParquetScan::next()
{
    if (!state_) {
        return std::nullopt;
    }
    const engine::DataChunk chunk(duckdb_fetch_chunk(state_->result.value));
    if (!chunk.handle) {
        if (duckdb_result_error(&state_->result.value)) {
            throw std::runtime_error("DuckDB Parquet scan failed while fetching a chunk");
        }
        state_.reset();
        return std::nullopt;
    }
    return engine::read_bigint_chunk(chunk.handle);
}

std::optional<EncodedProjection> ParquetScan::next_projection(std::size_t byte_limit)
{
    if (!state_) {
        return std::nullopt;
    }
    auto& chunk = state_->projection_chunk.handle;
    if (!chunk || state_->next_row == duckdb_data_chunk_get_size(chunk)) {
        duckdb_destroy_data_chunk(&chunk);
        chunk = duckdb_fetch_chunk(state_->result.value);
        state_->next_row = 0;
        if (!chunk) {
            if (duckdb_result_error(&state_->result.value)) {
                throw std::runtime_error("DuckDB Parquet scan failed while fetching a chunk");
            }
            state_.reset();
            return std::nullopt;
        }
    }
    struct Channel {
        void* data;
        std::uint64_t* validity;
        bool varchar;
    };
    std::vector<Channel> channels;
    std::vector<protocol::ProjectionColumn> output;
    for (idx_t index = 0; index < state_->columns.size(); ++index) {
        const auto vector = duckdb_data_chunk_get_vector(chunk, index);
        const bool varchar = state_->columns[index].type == ColumnType::varchar;
        channels.push_back({duckdb_vector_get_data(vector), duckdb_vector_get_validity(vector), varchar});
        if (varchar) {
            output.emplace_back(protocol::VarcharColumn{});
        } else {
            output.emplace_back(protocol::BigintColumn{});
        }
    }
    const auto start = state_->next_row;
    const auto end = duckdb_data_chunk_get_size(chunk);
    // 预留每列头部及首个有效位图字。每行额外预留一个有效位图字节。
    std::size_t bytes = 16 + 40 * channels.size();
    const auto row_bytes = 9 * channels.size();
    for (; state_->next_row < end; ++state_->next_row) {
        const auto row = state_->next_row;
        auto required = row_bytes;
        for (const auto& channel : channels) {
            if (channel.varchar && (!channel.validity || duckdb_validity_row_is_valid(channel.validity, row))) {
                required += duckdb_string_t_length(static_cast<duckdb_string_t*>(channel.data)[row]);
            }
        }
        if (bytes > byte_limit || required > byte_limit - bytes) {
            if (row == start) {
                throw std::invalid_argument("Trino VARCHAR projection row exceeds the output buffer");
            }
            break;
        }
        bytes += required;
        for (std::size_t index = 0; index < channels.size(); ++index) {
            const auto& channel = channels[index];
            const bool valid = !channel.validity || duckdb_validity_row_is_valid(channel.validity, row);
            if (channel.varchar) {
                auto& column = std::get<protocol::VarcharColumn>(output[index]);
                auto* value = static_cast<duckdb_string_t*>(channel.data) + row;
                if (valid) {
                    column.emplace_back(std::string_view(duckdb_string_t_data(value), duckdb_string_t_length(*value)));
                } else {
                    column.emplace_back(std::nullopt);
                }
            } else {
                auto& column = std::get<protocol::BigintColumn>(output[index]);
                column.push_back(valid ? std::optional<std::int64_t>(static_cast<std::int64_t*>(channel.data)[row]) : std::nullopt);
            }
        }
    }
    const auto rows = state_->next_row - start;
    return EncodedProjection{protocol::encode_projection(output, rows), rows};
}

BigintRows scan_bigint(duckdb_connection connection, const Split& split, std::int32_t field_id)
{
    ParquetScan scan(connection, split, {{field_id, ColumnType::bigint}});
    BigintRows output;
    while (auto chunk = scan.next()) {
        for (const auto& value : chunk->front()) {
            output.emplace_back(value);
        }
    }
    return output;
}

}
