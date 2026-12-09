#pragma once

#include "duckdb.h"

#include <string_view>

namespace xduckdb::engine {

// 将 DuckDB 错误类型映射为资源异常或普通执行错误，并附带来源阶段。
// resource 类错误由 Task 转为可观测的 ResourceLimitExceeded，其余错误按失败传播。
void check_duckdb_resource_error(duckdb_error_type type, const char* error, std::string_view phase);
// 检查 prepared statement 执行错误；语句句柄生命周期仍由 QueryPipeline 管理。
void check_duckdb_prepare_resource_error(duckdb_prepared_statement statement, std::string_view phase);

}
