#include "engine/query_memory.hpp"

#include "engine/duckdb_error.hpp"
#include "duckdb.h"

#include <string>
#include <stdexcept>

namespace xduckdb::engine {

void apply_connection_operator_memory_limit(_duckdb_connection* connection, std::uint64_t bytes)
{
    if (!connection) {
        throw std::invalid_argument("Query operator memory limit requires a DuckDB connection");
    }
    if (bytes == 0) {
        return;
    }
    // 固定版本的 operator_memory_limit 是 Connection-local 设置。SQL 字符串只包含
    // 已校验的无符号整数，不接收 TaskUpdate 中的任意文本，避免 SQL 注入。
    const auto sql = "SET operator_memory_limit = '" + std::to_string(bytes) + "B'";
    duckdb_result result{};
    const auto status = duckdb_query(connection, sql.c_str(), &result);
    if (status != DuckDBSuccess) {
        const auto error_type = duckdb_result_error_type(&result);
        const char* error_text = duckdb_result_error(&result);
        const std::string error = error_text ? error_text : "";
        duckdb_destroy_result(&result);
        check_duckdb_resource_error(error_type, error.c_str(), "Query operator memory setting");
        throw std::runtime_error("Could not apply the Query operator memory limit");
    }
    duckdb_destroy_result(&result);
}

}
