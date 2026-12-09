#include "engine/temporary_table.hpp"
#include "engine/duckdb_error.hpp"

#include "task/resource_limit.hpp"

#include <algorithm>
#include <stdexcept>
#include <type_traits>

namespace xduckdb::engine {
namespace {

using namespace protocol;

// Appender 的暂存分配独立于 DuckDB Buffer Manager，按批提交。
constexpr std::size_t batch_bytes = 1024 * 1024;

[[noreturn]] void result_failure(duckdb_result& result, const char* phase)
{
    try {
        check_duckdb_resource_error(duckdb_result_error_type(&result), duckdb_result_error(&result), phase);
    } catch (...) {
        duckdb_destroy_result(&result);
        throw;
    }
    duckdb_destroy_result(&result);
    throw std::runtime_error(std::string("DuckDB ") + phase + " failed");
}

struct StorageType {
    duckdb_type type;
    const char* sql;
};

StorageType storage_type(BlockType type)
{
    switch (type) {
        case BlockType::long_array: return {DUCKDB_TYPE_BIGINT, "BIGINT"};
        case BlockType::variable_width: return {DUCKDB_TYPE_BLOB, "BLOB"};
        case BlockType::int_array: return {DUCKDB_TYPE_INTEGER, "INTEGER"};
        case BlockType::int128_array: return {DUCKDB_TYPE_HUGEINT, "HUGEINT"};
        case BlockType::bit_array: return {DUCKDB_TYPE_BOOLEAN, "BOOLEAN"};
    }
    throw std::invalid_argument("Unsupported Trino storage type");
}

template <typename T>
void set_value(duckdb_vector vector, std::size_t row, T value)
{
    if constexpr (std::is_same_v<T, std::string_view>) {
        duckdb_vector_assign_string_element_len(vector, row, value.empty() ? "" : value.data(), value.size());
    } else if constexpr (std::is_same_v<T, Int128>) {
        static_cast<duckdb_hugeint*>(duckdb_vector_get_data(vector))[row] = {value.low, value.high};
    } else {
        static_cast<T*>(duckdb_vector_get_data(vector))[row] = value;
    }
}

template <typename T>
T get_value(void* data, std::size_t row)
{
    if constexpr (std::is_same_v<T, std::string_view>) {
        auto* value = static_cast<duckdb_string_t*>(data) + row;
        return {duckdb_string_t_data(value), duckdb_string_t_length(*value)};
    } else if constexpr (std::is_same_v<T, Int128>) {
        const auto value = static_cast<duckdb_hugeint*>(data)[row];
        return {value.upper, value.lower};
    } else {
        return static_cast<const T*>(data)[row];
    }
}

}

std::string column_name(std::size_t channel)
{
    return "c" + std::to_string(channel);
}

TemporaryTable::TemporaryTable(duckdb_connection connection, const std::string& name,
                               const std::vector<BlockType>& layout)
    : layout_(layout)
{
    auto sql = "CREATE TEMP TABLE " + name + " (";
    for (std::size_t channel = 0; channel < layout_.size(); ++channel) {
        if (channel != 0) sql += ", ";
        sql += column_name(channel) + " " + storage_type(layout_[channel]).sql;
    }
    sql += ')';
    duckdb_result result{};
    const auto status = duckdb_query(connection, sql.c_str(), &result);
    if (status != DuckDBSuccess) {
        result_failure(result, "temporary table creation");
    }
    duckdb_destroy_result(&result);
    std::vector<duckdb_logical_type> types;
    types.reserve(layout_.size());
    for (const auto type : layout_) {
        types.push_back(duckdb_create_logical_type(storage_type(type).type));
    }
    if (std::all_of(types.begin(), types.end(), [](auto type) { return type != nullptr; })) {
        chunk_.handle = duckdb_create_data_chunk(types.data(), types.size());
    }
    for (auto& type : types) duckdb_destroy_logical_type(&type);
    if (!chunk_.handle) {
        throw std::runtime_error("Could not create a DuckDB temporary input chunk");
    }
    if (duckdb_appender_create(connection, nullptr, name.c_str(), &appender_) != DuckDBSuccess) {
        duckdb_appender_destroy(&appender_);
        throw std::runtime_error("Could not open a DuckDB temporary input appender");
    }
}

TemporaryTable::~TemporaryTable()
{
    if (appender_) {
        duckdb_appender_clear(appender_);
        duckdb_appender_destroy(&appender_);
    }
}

void TemporaryTable::append(const ProjectionPage& page)
{
    if (!appender_) {
        throw std::logic_error("DuckDB temporary table input is closed");
    }
    require_projection_layout(page, layout_);
    const auto rows = std::visit([](const auto& column) { return column.size(); }, page.front());
    for (const auto& column : page) {
        if (std::visit([](const auto& values) { return values.size(); }, column) != rows) {
            throw std::invalid_argument("Trino input columns have different position counts");
        }
    }
    const auto chunk = chunk_.handle;
    const auto capacity = duckdb_vector_size();
    for (std::size_t start = 0; start < rows;) {
        std::size_t count = 0;
        while (count < capacity && start + count < rows) {
            const auto bytes = projection_row_bytes(page, start + count);
            if (bytes > batch_bytes) {
                throw task::ResourceLimitExceeded("A Trino input row exceeds the appender batch budget");
            }
            if (bytes > batch_bytes - pending_bytes_) break;
            pending_bytes_ += bytes;
            ++count;
        }
        if (count == 0) {
            flush();
            continue;
        }
        write_projection_chunk(chunk, page, start, count);
        if (duckdb_append_data_chunk(appender_, chunk) != DuckDBSuccess) {
            fail("temporary input append");
        }
        start += count;
    }
}

void TemporaryTable::flush()
{
    if (duckdb_appender_flush(appender_) != DuckDBSuccess) {
        fail("temporary input flush");
    }
    pending_bytes_ = 0;
}

void TemporaryTable::finish()
{
    flush();
    if (duckdb_appender_destroy(&appender_) != DuckDBSuccess) {
        throw std::runtime_error("Could not finish DuckDB temporary input");
    }
}

void TemporaryTable::fail(const char* operation)
{
    auto error = duckdb_appender_error_data(appender_);
    try {
        check_duckdb_resource_error(duckdb_error_data_error_type(error), duckdb_error_data_message(error), operation);
    } catch (...) {
        duckdb_destroy_error_data(&error);
        throw;
    }
    duckdb_destroy_error_data(&error);
    throw std::runtime_error(std::string("DuckDB ") + operation + " failed");
}

ProjectionStream::ProjectionStream(duckdb_connection connection, const std::string& sql,
                                   std::vector<BlockType> layout)
    : layout_(std::move(layout))
{
    duckdb_prepared_statement prepared = nullptr;
    if (duckdb_prepare(connection, sql.c_str(), &prepared) != DuckDBSuccess) {
        try {
            check_duckdb_prepare_resource_error(prepared, "local operator preparation");
        } catch (...) {
            duckdb_destroy_prepare(&prepared);
            throw;
        }
        duckdb_destroy_prepare(&prepared);
        throw std::runtime_error("DuckDB local operator preparation failed");
    }
    const auto status = duckdb_execute_prepared_streaming(prepared, &result_);
    duckdb_destroy_prepare(&prepared);
    if (status != DuckDBSuccess) {
        result_failure(result_, "local operator execution");
    }
}

ProjectionStream::~ProjectionStream()
{
    duckdb_destroy_data_chunk(&chunk_.handle);
    duckdb_destroy_result(&result_);
}

std::optional<iceberg::ProjectedRows> ProjectionStream::next()
{
    duckdb_destroy_data_chunk(&chunk_.handle);
    chunk_.handle = duckdb_fetch_chunk(result_);
    if (!chunk_.handle) {
        if (const auto error = duckdb_result_error(&result_)) {
            check_duckdb_resource_error(duckdb_result_error_type(&result_), error, "local operator read");
            throw std::runtime_error("DuckDB local operator read failed");
        }
        return std::nullopt;
    }
    return read_projection_chunk(chunk_.handle, layout_);
}

void write_projection_chunk(duckdb_data_chunk chunk, const ProjectionPage& columns,
                            std::size_t start, std::size_t count)
{
    duckdb_data_chunk_reset(chunk);
    for (std::size_t channel = 0; channel < columns.size(); ++channel) {
        const auto vector = duckdb_data_chunk_get_vector(chunk, channel);
        duckdb_vector_ensure_validity_writable(vector);
        auto* validity = duckdb_vector_get_validity(vector);
        std::visit([&](const auto& values) {
            for (std::size_t row = 0; row < count; ++row) {
                const auto& value = values[start + row];
                if (value) set_value(vector, row, *value);
                else duckdb_validity_set_row_invalid(validity, row);
            }
        }, columns[channel]);
    }
    duckdb_data_chunk_set_size(chunk, count);
}

iceberg::ProjectedRows read_projection_chunk(duckdb_data_chunk chunk, const std::vector<BlockType>& layout)
{
    if (duckdb_data_chunk_get_column_count(chunk) != layout.size()) {
        throw std::invalid_argument("DuckDB output width differs from the Trino projection");
    }
    const auto count = duckdb_data_chunk_get_size(chunk);
    ProjectionPage page;
    for (std::size_t channel = 0; channel < layout.size(); ++channel) {
        const auto vector = duckdb_data_chunk_get_vector(chunk, channel);
        auto* data = duckdb_vector_get_data(vector);
        auto* validity = duckdb_vector_get_validity(vector);
        page.push_back(empty_column(layout[channel]));
        std::visit([&](auto& values) {
            using Value = typename std::decay_t<decltype(values)>::value_type::value_type;
            values.reserve(count);
            for (std::size_t row = 0; row < count; ++row) {
                if (validity && !duckdb_validity_row_is_valid(validity, row)) values.emplace_back(std::nullopt);
                else values.emplace_back(get_value<Value>(data, row));
            }
        }, page.back());
    }
    return iceberg::ProjectedRows{std::move(page), count};
}

}
