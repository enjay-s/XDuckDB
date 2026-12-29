// Parquet schema 探测、Iceberg 字段 ID 映射和扫描 SQL 构造。
// 字段映射同时校验物理类型、逻辑类型和 schema 树结构，缺失字段只能按合同补 NULL。

#include "iceberg/parquet_query.hpp"

#include "engine/bigint_chunk.hpp"
#include "engine/duckdb_error.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace xduckdb::iceberg {

// SQL 只包含十六进制字符，外部值不会被解释为表达式。
std::string binary_literal(std::string_view value)
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string expression = "from_hex('";
    for (const unsigned char byte : value) {
        expression += digits[byte >> 4];
        expression += digits[byte & 15];
    }
    return expression + "')";
}

namespace {

struct Prepared {
    duckdb_prepared_statement handle = nullptr;
    ~Prepared() { duckdb_destroy_prepare(&handle); }
};

// 准备 Parquet 查询并绑定文件路径和可选 row group position 值。
// SQL 已由字段映射和白名单构造；path 是精确文件路径，positions 可空。
// 返回的 prepared handle 归调用方，失败时内部 statement 会释放。
duckdb_prepared_statement prepare(duckdb_connection connection, const std::string& sql,
                                  const std::string& path, duckdb_value positions = nullptr,
                                  const std::string* peer_path = nullptr)
{
    Prepared statement;
    if (duckdb_prepare(connection, sql.c_str(), &statement.handle) != DuckDBSuccess) {
        engine::check_duckdb_prepare_resource_error(statement.handle, "Parquet preparation");
        throw std::runtime_error("Could not prepare DuckDB Parquet query");
    }
    if (duckdb_bind_varchar_length(statement.handle, 1, path.data(), path.size()) != DuckDBSuccess ||
        (peer_path && duckdb_bind_varchar_length(statement.handle, 2, peer_path->data(), peer_path->size()) != DuckDBSuccess) ||
        (positions && duckdb_bind_value(statement.handle, 2, positions) != DuckDBSuccess)) {
        throw std::runtime_error("Could not prepare DuckDB Parquet query");
    }
    return std::exchange(statement.handle, nullptr);
}

class Result {
public:
    // 执行查询；stream=true 时调用方通过 C API 逐 chunk 读取，否则结果由 Result 持有。
    // connection 只在构造期间使用，Result 持有执行后的 duckdb_result。
    Result(duckdb_connection connection, const std::string& sql, const std::string& path, bool stream = false)
        : Result(prepare(connection, sql, path), stream) {}

    // 接管已 prepare 的句柄；构造成功后由 Result 负责销毁 result 和 prepared statement。
    Result(duckdb_prepared_statement prepared, bool stream)
    {
        Prepared statement{prepared};
        const auto executed = stream ? duckdb_execute_prepared_streaming(prepared, &value)
                                     : duckdb_execute_prepared(prepared, &value);
        if (executed != DuckDBSuccess) {
            try {
                engine::check_duckdb_resource_error(duckdb_result_error_type(&value), duckdb_result_error(&value),
                                                    "Parquet execution");
            } catch (...) {
                duckdb_destroy_result(&value);
                throw;
            }
            duckdb_destroy_result(&value);
            throw std::runtime_error("Could not execute DuckDB Parquet query");
        }
    }

    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;
    ~Result() { duckdb_destroy_result(&value); }

    duckdb_result value{};
};

// 累计一次 DuckDB 取 chunk 调用的稳态耗时；只覆盖 fetch，不覆盖后续编码。
class FetchElapsed {
public:
    explicit FetchElapsed(std::uint64_t& total_ns) : total_ns_(total_ns), start_(Clock::now()) {}
    ~FetchElapsed()
    {
        total_ns_ += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_).count());
    }

    FetchElapsed(const FetchElapsed&) = delete;
    FetchElapsed& operator=(const FetchElapsed&) = delete;

private:
    using Clock = std::chrono::steady_clock;
    std::uint64_t& total_ns_;
    const Clock::time_point start_;
};

// 转义 DuckDB SQL 标识符中的双引号，字段名不能直接拼接未转义文本。
// 只用于已通过 Parquet schema 校验的列名，不接受调用方任意 SQL 片段。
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

// 将已校验的 Iceberg 投影类型转换为 DuckDB 逻辑类型 SQL。
// DECIMAL 在此再次校验精度和刻度，防止计划层与扫描层的边界不一致。
std::string logical_type(const ColumnProjection& column)
{
    switch (column.type) {
        case ColumnType::bigint: return "BIGINT";
        case ColumnType::varchar: return "VARCHAR";
        case ColumnType::integer: return "INTEGER";
        case ColumnType::date: return "DATE";
        case ColumnType::boolean: return "BOOLEAN";
        case ColumnType::decimal:
            if (column.precision == 0 || column.precision > 38 || column.scale > column.precision) {
                throw std::invalid_argument("Invalid Iceberg decimal precision or scale");
            }
            return "DECIMAL(" + std::to_string(column.precision) + "," + std::to_string(column.scale) + ")";
    }
    throw std::invalid_argument("Unsupported Iceberg projection type");
}

// 将字符串编码为十六进制字面量，避免分区值中的引号或控制字符破坏 SQL。
// 输出是 DuckDB 可解码的纯 ASCII 表达式，不把原始字符串直接拼进 SQL。
std::string string_expression(std::string_view text)
{
    return "decode(" + binary_literal(text) + ')';
}

// 构造 identity 分区值表达式；当前仅支持 BIGINT 和 VARCHAR。
// NULL 与具体值分开生成，避免把 optional null 误编码成字符串 NULL。
std::string partition_expression(const protocol::Scalar& value, ColumnType type)
{
    if (type != ColumnType::bigint && type != ColumnType::varchar) {
        throw std::invalid_argument("Unsupported Iceberg identity partition type");
    }
    if (std::holds_alternative<std::monostate>(value)) {
        return type == ColumnType::varchar ? "NULL::VARCHAR" : "NULL::BIGINT";
    }
    if (type == ColumnType::bigint) {
        return "(" + std::to_string(std::get<std::int64_t>(value)) + ")::BIGINT";
    }
    return string_expression(std::get<std::string>(value));
}

// 查询 Parquet schema，建立 Iceberg field ID 到文件列表达式的映射并校验类型兼容性。
// 返回表达式只引用当前文件的顶层列或受控 NULL 表达式；分区列优先使用 Coordinator 下发值。
std::unordered_map<std::int32_t, std::string> field_expressions(
    duckdb_connection connection, const std::string& path, const std::vector<ColumnProjection>& columns,
    bool data_file = false, bool has_deletes = false,
    const std::unordered_map<std::int32_t, protocol::Scalar>& partitions = {},
    std::unordered_map<std::int32_t, std::vector<std::uint64_t>>* leaf_columns = nullptr)
{
    Result schema(connection,
        "SELECT field_id, name, coalesce(num_children, 0), type, duckdb_type, repetition_type "
        "FROM parquet_schema(?) ORDER BY column_id", path);
    const auto size = duckdb_row_count(&schema.value);
    if (size < 2 || duckdb_value_int64(&schema.value, 2, 0) <= 0) {
        throw std::invalid_argument("Expected a nonempty Parquet schema");
    }
    const auto text = [&](idx_t column, idx_t row) {
        const auto value = duckdb_value_string(&schema.value, column, row);
        std::unique_ptr<char, decltype(&duckdb_free)> owner(value.data, duckdb_free);
        return owner ? std::string(owner.get(), value.size) : std::string{};
    };
    std::unordered_map<std::int32_t, idx_t> fields;
    std::unordered_set<std::int64_t> nested_fields;
    std::unordered_set<std::string> column_names;
    bool all_top_level_ids = true;
    std::uint64_t descendants = 0;
    std::uint64_t top_level_columns = 0;
    std::int32_t top_level_field_id = -1;
    std::uint64_t leaf_id = 0;
    for (idx_t row = 1; row < size; ++row) {
        const auto children = duckdb_value_int64(&schema.value, 2, row);
        if (children < 0 || static_cast<std::uint64_t>(children) > size - row - 1) {
            throw std::invalid_argument("Invalid Parquet schema tree");
        }
        const auto id = duckdb_value_int64(&schema.value, 0, row);
        if (descendants != 0) {
            descendants = descendants - 1 + children;
            if (children == 0) {
                if (leaf_columns && top_level_field_id > 0) {
                    (*leaf_columns)[top_level_field_id].push_back(leaf_id);
                }
                ++leaf_id;
            }
            if (id > 0) {
                nested_fields.insert(id);
            }
            continue;
        }
        descendants = children;
        top_level_field_id = id;
        ++top_level_columns;
        auto name = text(1, row);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return std::tolower(ch); });
        if (name.empty() || !column_names.insert(name).second ||
            (data_file && (name == "file_row_group_number" || (has_deletes && name == "file_row_number")))) {
            throw std::invalid_argument("Ambiguous Parquet column name");
        }
        if (id <= 0 || id > std::numeric_limits<std::int32_t>::max()) {
            all_top_level_ids = false;
        } else if (!fields.emplace(id, row).second) {
            throw std::invalid_argument("Duplicate top-level Parquet field ID");
        }
        if (children == 0 && leaf_columns && id > 0) {
            (*leaf_columns)[id].push_back(leaf_id);
            ++leaf_id;
        }
    }
    if (descendants != 0 || top_level_columns != duckdb_value_uint64(&schema.value, 2, 0)) {
        throw std::invalid_argument("Invalid Parquet schema tree");
    }
    std::unordered_map<std::int32_t, std::string> expressions;
    for (const auto& column : columns) {
        const auto id = column.field_id;
        if (id <= 0 || nested_fields.count(id) != 0) {
            throw std::invalid_argument("Expected a positive top-level Iceberg field ID");
        }
        const auto partition = partitions.find(id);
        if (partition != partitions.end()) {
            expressions.emplace(id, partition_expression(partition->second, column.type));
            continue;
        }
        const auto expected = logical_type(column);
        const auto found = fields.find(id);
        if (found == fields.end()) {
            if (!column.missing_is_null || !all_top_level_ids) {
                throw std::invalid_argument("Required Parquet field is absent or file field IDs are incomplete");
            }
            const auto expression = "NULL::" + expected;
            const auto [entry, inserted] = expressions.emplace(id, expression);
            if (!inserted && entry->second != expression) {
                throw std::invalid_argument("Missing Iceberg field ID has conflicting types");
            }
            continue;
        }
        const auto row = found->second;
        const auto physical = text(3, row);
        const bool physical_matches = column.type == ColumnType::decimal ||
            physical == (column.type == ColumnType::varchar ? "BYTE_ARRAY" :
                         column.type == ColumnType::bigint ? "INT64" :
                         column.type == ColumnType::boolean ? "BOOLEAN" : "INT32");
        if (duckdb_value_int64(&schema.value, 2, row) != 0 || text(5, row) == "REPEATED" ||
            !physical_matches || text(4, row) != expected) {
            throw std::invalid_argument("Parquet field ID has an incompatible physical or logical type");
        }
        expressions.emplace(id, quote_identifier(text(1, row)));
    }
    return expressions;
}

// 根据同一次 parquet_metadata 读回的聚合账本计算选中 split 的物理指标。
ParquetInputMetrics physical_metrics(
    const std::vector<std::uint64_t>& selected_groups,
    const std::unordered_map<std::uint64_t, std::uint64_t>& group_bytes,
    const std::unordered_map<std::uint64_t, std::uint64_t>& group_rows)
{
    if (selected_groups.empty()) {
        return {};
    }
    std::uint64_t compressed_bytes = 0;
    std::uint64_t selected_rows = 0;
    for (const auto group : selected_groups) {
        const auto bytes = group_bytes.find(group);
        if (bytes != group_bytes.end()) {
            compressed_bytes += bytes->second;
        }
        const auto rows = group_rows.find(group);
        if (rows == group_rows.end()) {
            throw std::invalid_argument("Selected Parquet row group is missing metadata");
        }
        selected_rows += rows->second;
    }
    return {compressed_bytes, selected_rows};
}

// 计算 Trino Block.getSizeInBytes() 对应的 Page 逻辑载荷。
// 固定宽度列按位置计费（NULL 也占位），VARCHAR 仅对非空字符串增加载荷长度。
std::uint64_t projection_page_bytes(const std::vector<protocol::ProjectionColumn>& columns, std::size_t rows)
{
    std::uint64_t bytes = 0;
    for (const auto& column : columns) {
        bytes += std::visit([rows](const auto& values) -> std::uint64_t {
            using Column = std::decay_t<decltype(values)>;
            if constexpr (std::is_same_v<Column, protocol::VarcharColumn>) {
                std::uint64_t varchar_bytes = 5 * rows;
                for (const auto& value : values) {
                    if (value) varchar_bytes += value->size();
                }
                return varchar_bytes;
            } else if constexpr (std::is_same_v<Column, protocol::BigintColumn>) {
                return 9 * rows;
            } else if constexpr (std::is_same_v<Column, protocol::Int32Column>) {
                return 5 * rows;
            } else if constexpr (std::is_same_v<Column, protocol::Int128Column>) {
                return 17 * rows;
            } else if constexpr (std::is_same_v<Column, protocol::BooleanColumn>) {
                return 2 * rows;
            } else if constexpr (std::is_same_v<Column, protocol::ByteColumn>) {
                return 2 * rows;
            }
        }, column);
    }
    return bytes;
}

// 将内部比较操作映射为安全的 SQL 运算符。
// 运算符来自计划绑定白名单，未知枚举值必须失败而不是拼接默认条件。
const char* comparison_operator(Comparison operation)
{
    switch (operation) {
        case Comparison::equal: return "=";
        case Comparison::less: return "<";
        case Comparison::less_equal: return "<=";
    }
    throw std::invalid_argument("Unknown Iceberg column comparison");
}

}

struct ParquetScan::State {
    State(Prepared& statement, const std::vector<ColumnProjection>& projection)
        : result(std::exchange(statement.handle, nullptr), true), columns(projection) {}

    Result result;
    std::vector<ColumnProjection> columns;
    engine::DataChunk projection_chunk;
    idx_t next_row = 0;
};

namespace {

// 读取 Parquet footer 的行数和文件大小，并与 Iceberg split 或删除文件声明核对。
// 元数据不一致时拒绝扫描，避免按错误记录边界应用位置删除。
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

    // 加载一个数据文件的全部位置删除，只保留匹配 data_location 的绝对行号。
    // 每个删除文件先核对 footer 行数，再校验流式读取数量和每条记录，防止越界删除。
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
            const auto names = field_expressions(connection, file.path, fields);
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
            if (const auto error = duckdb_result_error(&rows.value)) {
                engine::check_duckdb_resource_error(duckdb_result_error_type(&rows.value), error, "Parquet delete read");
                throw std::runtime_error("Iceberg position delete scan returned an error");
            }
            if (seen != file.record_count) {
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

// 逐文件解析字段 ID、行组和谓词。空 SQL 表示 split 未命中行组。
// projection、predicate、like 和 delete positions 共用同一 schema 映射和精确文件路径合同。
static std::string parquet_input_sql(
    duckdb_connection connection, const Split& split, const std::vector<ColumnProjection>& projection,
    const std::optional<ColumnComparison>& predicate, const std::unordered_map<std::int32_t, protocol::Scalar>& partitions,
    const std::optional<LikePredicate>& like, bool alias_columns,
    ParquetInputMetrics* metrics, DeletePositions& positions)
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
        ids_to_read.push_back(predicate->left);
        ids_to_read.push_back(predicate->right);
    }
    if (like) ids_to_read.push_back(like->column);
    std::unordered_map<std::int32_t, std::vector<std::uint64_t>> leaf_columns;
    const auto names = field_expressions(connection, split.path, ids_to_read, true, has_deletes,
                                         partitions, &leaf_columns);
    std::string columns;
    for (std::size_t channel = 0; channel < projection.size(); ++channel) {
        if (!columns.empty()) {
            columns += ", ";
        }
        columns += names.at(projection[channel].field_id);
        if (alias_columns) {
            columns += " AS c" + std::to_string(channel);
        }
    }
    std::unordered_set<std::uint64_t> metric_column_ids;
    if (metrics) {
        for (const auto& column : ids_to_read) {
            if (column.missing_is_null) continue;
            if (partitions.find(column.field_id) != partitions.end()) continue;
            const auto found = leaf_columns.find(column.field_id);
            if (found != leaf_columns.end()) {
                metric_column_ids.insert(found->second.begin(), found->second.end());
            }
        }
    }
    std::vector<RowGroup> groups;
    std::unordered_map<std::uint64_t, std::uint64_t> group_bytes;
    std::unordered_map<std::uint64_t, std::uint64_t> group_rows;
    {
        Result footer(connection,
            "SELECT row_group_id, least(data_page_offset, "
            "CASE WHEN dictionary_page_offset > 0 THEN dictionary_page_offset END), "
            "row_group_num_rows, column_id, total_compressed_size "
            "FROM parquet_metadata(?) ORDER BY row_group_id, column_id",
            split.path);
        for (idx_t row = 0; row < duckdb_row_count(&footer.value); ++row) {
            const auto row_group = duckdb_value_uint64(&footer.value, 0, row);
            const auto offset_is_null = duckdb_value_is_null(&footer.value, 1, row);
            const auto row_count = duckdb_value_uint64(&footer.value, 2, row);
            const auto column_id = duckdb_value_uint64(&footer.value, 3, row);
            const auto compressed_size = duckdb_value_uint64(&footer.value, 4, row);
            group_rows[row_group] = std::max(group_rows[row_group], row_count);
            if (metrics && metric_column_ids.count(column_id)) {
                group_bytes[row_group] += compressed_size;
            }
            if (column_id != 0) {
                continue;
            }
            if (offset_is_null) {
                throw std::invalid_argument("Parquet row group does not have a page offset");
            }
            groups.push_back({row_group, duckdb_value_uint64(&footer.value, 1, row)});
        }
    }
    const auto selected = select_row_groups(split, groups);
    if (selected.empty()) {
        return {};
    }
    if (metrics) {
        *metrics = physical_metrics(selected, group_bytes, group_rows);
    }

    auto sql = "SELECT " + columns + " FROM read_parquet(?, hive_partitioning = false) WHERE TRUE";
    // 行组偏移严格递增，连续 split 选中的行组必然连续。整文件无需读取虚拟行组列。
    if (selected.size() != groups.size()) {
        sql += " AND file_row_group_number BETWEEN " + std::to_string(selected.front()) +
               " AND " + std::to_string(selected.back());
    }
    if (predicate) {
        const auto& left = names.at(predicate->left.field_id);
        const auto& right = names.at(predicate->right.field_id);
        sql += " AND " + left + " " + comparison_operator(predicate->operation) + " " + right;
    }
    if (like) {
        sql += " AND " + names.at(like->column.field_id) + (like->negated ? " NOT LIKE " : " LIKE ") +
            string_expression(like->pattern);
        if (like->escape) sql += " ESCAPE " + string_expression(*like->escape);
    }
    if (has_deletes) {
        positions.load(connection, split);
        if (positions.list) {
            sql += " AND file_row_number NOT IN (SELECT unnest(?::BIGINT[]))";
        }
    }
    return sql;
}

bool can_pair_scan(const Split& split)
{
    return split.path.compare(0, 5, "s3://") != 0 && split.position_deletes.empty() &&
           split.partition_blocks.empty();
}

duckdb_prepared_statement prepare_parquet_query(
    duckdb_connection connection, const Split& split, const std::vector<ColumnProjection>& projection,
    const std::optional<ColumnComparison>& predicate, const std::unordered_map<std::int32_t, protocol::Scalar>& partitions,
    const std::optional<LikePredicate>& like, const ParquetQuery* pipeline, ParquetInputMetrics* metrics,
    const Split* peer)
{
    DeletePositions positions;
    const auto* first = &split.path;
    const std::string* second = nullptr;
    auto sql = parquet_input_sql(connection, split, projection, predicate, partitions, like, pipeline != nullptr,
                                 metrics, positions);
    if (peer) {
        if (!can_pair_scan(split) || !can_pair_scan(*peer) || !partitions.empty() ||
            (pipeline && pipeline->select != "SELECT *")) {
            throw std::invalid_argument("Expected two independent local scan splits");
        }
        // UNION ALL 保留相邻区间、重复行和各文件自己的字段映射，交由同一 DuckDB 调度器并行取数。
        ParquetInputMetrics other;
        auto next = parquet_input_sql(connection, *peer, projection, predicate, partitions, like, pipeline != nullptr,
                                      metrics ? &other : nullptr, positions);
        if (sql.empty()) {
            sql = std::move(next);
            first = &peer->path;
        } else if (!next.empty()) {
            sql += " UNION ALL " + next;
            second = &peer->path;
        }
        if (metrics) {
            metrics->compressed_bytes += other.compressed_bytes;
            metrics->selected_rows += other.selected_rows;
        }
    }
    if (sql.empty()) return nullptr;
    if (pipeline) {
        auto select = pipeline->select;
        if (!pipeline->output_channels.empty()) {
            if (select != "SELECT *") throw std::invalid_argument("Cannot project an aggregate scan");
            select = "SELECT ";
            for (std::size_t i = 0; i < pipeline->output_channels.size(); ++i) {
                const auto channel = pipeline->output_channels[i];
                if (channel >= projection.size()) throw std::invalid_argument("Invalid Parquet output channel");
                if (i) select += ", ";
                select += "c" + std::to_string(channel);
            }
        }
        sql = select + " FROM (" + sql + ") AS iceberg_input" + pipeline->suffix;
    }
    return prepare(connection, sql, *first, positions.list, second);
}

// 构造扫描并立即校验 DuckDB 返回列的逻辑类型与计划投影一致。
// prepare 返回空句柄时表示没有选中行组，此时对象仍有效但 next* 直接返回结束。
ParquetScan::ParquetScan(duckdb_connection connection, const Split& split, const std::vector<ColumnProjection>& projection,
                         std::optional<ColumnComparison> predicate,
                         const std::unordered_map<std::int32_t, protocol::Scalar>& partitions,
                         const std::optional<LikePredicate>& like, const ParquetQuery* filter, const Split* peer)
{
    ParquetInputMetrics metrics;
    Prepared statement{prepare_parquet_query(
        connection, split, projection, predicate, partitions, like, filter, &metrics, peer)};
    if (!statement.handle) {
        return;
    }
    input_metrics_.compressed_bytes = metrics.compressed_bytes;
    input_metrics_.selected_rows = metrics.selected_rows;
    std::vector<ColumnProjection> output;
    if (filter) {
        for (const auto channel : filter->output_channels) output.push_back(projection.at(channel));
    }
    state_ = std::make_unique<State>(statement, output.empty() ? projection : output);
    for (idx_t index = 0; index < state_->columns.size(); ++index) {
        const auto& column = state_->columns[index];
        auto type = duckdb_column_logical_type(&state_->result.value, index);
        const auto actual = duckdb_get_type_id(type);
        const auto expected = [&] {
            switch (column.type) {
                case ColumnType::bigint: return DUCKDB_TYPE_BIGINT;
                case ColumnType::varchar: return DUCKDB_TYPE_VARCHAR;
                case ColumnType::integer: return DUCKDB_TYPE_INTEGER;
                case ColumnType::date: return DUCKDB_TYPE_DATE;
                case ColumnType::decimal: return DUCKDB_TYPE_DECIMAL;
                case ColumnType::boolean: return DUCKDB_TYPE_BOOLEAN;
            }
            return DUCKDB_TYPE_INVALID;
        }();
        const bool matches = actual == expected && (expected != DUCKDB_TYPE_DECIMAL ||
            (duckdb_decimal_width(type) == column.precision && duckdb_decimal_scale(type) == column.scale));
        duckdb_destroy_logical_type(&type);
        if (!matches) {
            throw std::invalid_argument("Parquet field type differs from the Trino projection");
        }
    }
}

ParquetScan::~ParquetScan() = default;

ParquetInputMetrics ParquetScan::input_metrics() const
{
    return input_metrics_;
}

// 读取下一个 DuckDB chunk 并转换为单 BIGINT 页。
// 成功结束时释放流式 Result；底层错误优先映射为资源错误，其余按扫描失败抛出。
std::optional<protocol::BigintPage> ParquetScan::next()
{
    if (!state_) {
        return std::nullopt;
    }
    duckdb_data_chunk chunk_handle = nullptr;
    {
        FetchElapsed elapsed(input_metrics_.read_ns);
        chunk_handle = duckdb_fetch_chunk(state_->result.value);
    }
    const engine::DataChunk chunk(chunk_handle);
    if (!chunk.handle) {
        if (const auto error = duckdb_result_error(&state_->result.value)) {
            engine::check_duckdb_resource_error(duckdb_result_error_type(&state_->result.value), error, "Parquet read");
            throw std::runtime_error("DuckDB Parquet scan failed while fetching a chunk");
        }
        state_.reset();
        return std::nullopt;
    }
    auto page = engine::read_bigint_chunk(chunk.handle);
    if (!page.empty()) {
        input_metrics_.processed_rows += page.front().size();
        input_metrics_.processed_bytes += 9 * page.front().size();
    }
    return page;
}

// 按 byte_limit 切分投影批次，同时保留 DuckDB chunk 内 VARCHAR 的 string_view。
// byte_limit 是逻辑编码预算而不是精确字节数；单行超限时直接失败，不返回截断行。
std::optional<ProjectedRows> ParquetScan::next_columns(std::size_t byte_limit)
{
    if (!state_) {
        return std::nullopt;
    }
    // byte_limit 只限制本次返回批次；同一 DuckDB chunk 可以拆成多个 Trino Page，
    // 因此 processed 指标必须在每次实际返回时累计，不能按 fetch_chunk 计数。
    auto& chunk = state_->projection_chunk.handle;
    if (!chunk || state_->next_row == duckdb_data_chunk_get_size(chunk)) {
        duckdb_destroy_data_chunk(&chunk);
        {
            FetchElapsed elapsed(input_metrics_.read_ns);
            chunk = duckdb_fetch_chunk(state_->result.value);
        }
        state_->next_row = 0;
        if (!chunk) {
            if (const auto error = duckdb_result_error(&state_->result.value)) {
                engine::check_duckdb_resource_error(duckdb_result_error_type(&state_->result.value), error, "Parquet read");
                throw std::runtime_error("DuckDB Parquet scan failed while fetching a chunk");
            }
            state_.reset();
            return std::nullopt;
        }
    }
    struct Channel {
        void* data;
        std::uint64_t* validity;
        duckdb_type storage;
    };
    std::vector<Channel> channels;
    std::vector<protocol::ProjectionColumn> output;
    for (idx_t index = 0; index < state_->columns.size(); ++index) {
        const auto vector = duckdb_data_chunk_get_vector(chunk, index);
        auto type = duckdb_vector_get_column_type(vector);
        const auto kind = duckdb_get_type_id(type);
        const auto storage = kind == DUCKDB_TYPE_DECIMAL ? duckdb_decimal_internal_type(type) : kind;
        duckdb_destroy_logical_type(&type);
        channels.push_back({duckdb_vector_get_data(vector), duckdb_vector_get_validity(vector), storage});
        switch (storage) {
            case DUCKDB_TYPE_VARCHAR: output.emplace_back(protocol::VarcharColumn{}); break;
            case DUCKDB_TYPE_BOOLEAN: output.emplace_back(protocol::BooleanColumn{}); break;
            case DUCKDB_TYPE_INTEGER:
                if (kind == DUCKDB_TYPE_DECIMAL) output.emplace_back(protocol::BigintColumn{});
                else output.emplace_back(protocol::Int32Column{});
                break;
            case DUCKDB_TYPE_DATE: output.emplace_back(protocol::Int32Column{}); break;
            case DUCKDB_TYPE_HUGEINT: output.emplace_back(protocol::Int128Column{}); break;
            case DUCKDB_TYPE_SMALLINT:
            case DUCKDB_TYPE_BIGINT: output.emplace_back(protocol::BigintColumn{}); break;
            default: throw std::invalid_argument("Unsupported DuckDB projection storage");
        }
    }
    const auto start = state_->next_row;
    const auto end = duckdb_data_chunk_get_size(chunk);
    // 预留每列头部及首个有效位图字。每行额外预留一个有效位图字节。
    std::size_t bytes = 16 + 40 * channels.size();
    std::size_t row_bytes = 9 * channels.size();
    bool fixed_width = true;
    for (const auto& channel : channels) {
        if (channel.storage == DUCKDB_TYPE_HUGEINT) row_bytes += 8;
        if (channel.storage == DUCKDB_TYPE_VARCHAR) fixed_width = false;
    }
    // 定长列的 NULL 和非 NULL 预算相同，不必为每行遍历所有列。
    if (fixed_width && row_bytes != 0 && bytes <= byte_limit && row_bytes <= byte_limit - bytes) {
        state_->next_row += std::min<std::size_t>(end - start, (byte_limit - bytes) / row_bytes);
    } else {
        for (; state_->next_row < end; ++state_->next_row) {
            const auto row = state_->next_row;
            auto required = row_bytes;
            for (const auto& channel : channels) {
                if (channel.storage == DUCKDB_TYPE_VARCHAR &&
                    (!channel.validity || duckdb_validity_row_is_valid(channel.validity, row))) {
                    required += duckdb_string_t_length(static_cast<duckdb_string_t*>(channel.data)[row]);
                }
            }
            if (bytes > byte_limit || required > byte_limit - bytes) {
                if (row == start) {
                    throw std::invalid_argument("Trino projection row exceeds the output buffer");
                }
                break;
            }
            bytes += required;
        }
    }
    const auto count = state_->next_row - start;
    // 按列分派一次并预留整批容量。先完成字节预算检查，避免跨越当前 chunk 的视图生命周期。
    for (std::size_t index = 0; index < channels.size(); ++index) {
        const auto& channel = channels[index];
        std::visit([&](auto& column) {
            using Column = std::decay_t<decltype(column)>;
            column.reserve(count);
            for (auto row = start; row < state_->next_row; ++row) {
                const bool valid = !channel.validity || duckdb_validity_row_is_valid(channel.validity, row);
                if (!valid) {
                    column.emplace_back(std::nullopt);
                } else if constexpr (std::is_same_v<Column, protocol::VarcharColumn>) {
                    auto* value = static_cast<duckdb_string_t*>(channel.data) + row;
                    // 这里只保存指向当前 DuckDB chunk 的 string_view；
                    // 调用方必须在下次 fetch_chunk、chunk 替换或 ParquetScan 析构前编码/复制。
                    column.emplace_back(std::string_view(duckdb_string_t_data(value), duckdb_string_t_length(*value)));
                } else if constexpr (std::is_same_v<Column, protocol::Int128Column>) {
                    const auto value = static_cast<duckdb_hugeint*>(channel.data)[row];
                    column.emplace_back(protocol::Int128{value.upper, value.lower});
                } else if constexpr (std::is_same_v<Column, protocol::BooleanColumn>) {
                    column.emplace_back(static_cast<bool*>(channel.data)[row]);
                } else if constexpr (std::is_same_v<Column, protocol::Int32Column>) {
                    if (channel.storage == DUCKDB_TYPE_DATE) {
                        column.emplace_back(static_cast<duckdb_date*>(channel.data)[row].days);
                    } else {
                        column.emplace_back(static_cast<std::int32_t*>(channel.data)[row]);
                    }
                } else {
                    switch (channel.storage) {
                        case DUCKDB_TYPE_SMALLINT: column.emplace_back(static_cast<std::int16_t*>(channel.data)[row]); break;
                        case DUCKDB_TYPE_INTEGER: column.emplace_back(static_cast<std::int32_t*>(channel.data)[row]); break;
                        case DUCKDB_TYPE_BIGINT: column.emplace_back(static_cast<std::int64_t*>(channel.data)[row]); break;
                        default: throw std::invalid_argument("Unsupported fixed-width DuckDB projection");
                    }
                }
            }
        }, output[index]);
    }
    input_metrics_.processed_rows += count;
    input_metrics_.processed_bytes += projection_page_bytes(output, count);
    return ProjectedRows{std::move(output), count};
}

// 读取并立即编码一个投影批次。返回的 bytes 已脱离 DuckDB chunk 生命周期。
std::optional<EncodedProjection> ParquetScan::next_projection(std::size_t byte_limit)
{
    const auto batch = next_columns(byte_limit);
    if (!batch) {
        return std::nullopt;
    }
    return EncodedProjection{protocol::encode_projection(batch->columns, batch->count), batch->count};
}

// 组件测试入口：读取单个 BIGINT 字段的全部行并复制为 optional 值。
// 它用于验证 split、字段 ID 和行组选择，不作为生产 Task 的流式路径。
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
