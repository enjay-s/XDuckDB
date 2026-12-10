#pragma once

#include "duckdb.h"

#include <string_view>

namespace xduckdb::engine {

// 错误分类只处理能够稳定归因的 DuckDB OOM/spill。固定版本把溢写目录超限也报告为
// OUT_OF_MEMORY，因此实现还会核对错误文案中的两个固定特征；不能把所有 OOM 都
// 标记为 spill，也不能把原始内部错误直接暴露给 Coordinator。
//
// 命中资源合同后抛出 task::ResourceLimitExceeded，由 ScanTask 保存 Kind 并映射
// 到 Trino 错误码；非资源错误直接返回，由调用方按普通执行异常收敛为 Task 失败。
void check_duckdb_resource_error(duckdb_error_type type, const char* error, std::string_view phase);
// 检查 prepared statement 执行错误；语句句柄生命周期仍由 QueryPipeline 管理。
// PreparedStatement 失败后仍可能保留详细错误对象，此函数读取该对象完成同一分类，
// 但不销毁 statement；句柄仍由 QueryPipeline 析构释放。
void check_duckdb_prepare_resource_error(duckdb_prepared_statement statement, std::string_view phase);

}
