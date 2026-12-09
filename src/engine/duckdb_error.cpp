#include "engine/duckdb_error.hpp"

#include "duckdb/main/capi/capi_internal.hpp"
#include "task/resource_limit.hpp"

namespace xduckdb::engine {

// 将 DuckDB C API 错误分类收敛为 Worker 资源错误。只有 OOM 类错误继续区分内存和 spill，其他错误保持普通失败。
void check_duckdb_resource_error(duckdb_error_type type, const char* error, std::string_view phase)
{
    if (type != DUCKDB_ERROR_OUT_OF_MEMORY) return;
    // 固定版本把溢写目录超限也归为 OUT_OF_MEMORY。只识别该异常的固定文字，报文不透出原始错误。
    const std::string_view message = error ? error : "";
    const bool spill = message.find("failed to offload data block of size ") != std::string_view::npos &&
                       message.find("This limit was set by the 'max_temp_directory_size' setting.") != std::string_view::npos;
    using Kind = task::ResourceLimitExceeded::Kind;
    throw task::ResourceLimitExceeded(
        std::string(spill ? "DuckDB spill limit exceeded during " : "DuckDB memory exhausted during ") +
            std::string(phase), spill ? Kind::duckdb_spill : Kind::duckdb_memory);
}

// PreparedStatement 在 C API 返回失败时仍可能持有详细错误；这里直接读取固定版本错误数据并做同一分类。
void check_duckdb_prepare_resource_error(duckdb_prepared_statement statement, std::string_view phase)
{
    const auto* prepared = reinterpret_cast<const duckdb::PreparedStatementWrapper*>(statement);
    if (prepared && prepared->error_data.HasError() && prepared->error_data.Type() == duckdb::ExceptionType::OUT_OF_MEMORY) {
        check_duckdb_resource_error(DUCKDB_ERROR_OUT_OF_MEMORY,
                                    prepared->error_data.RawMessage().c_str(), phase);
    }
}

}
