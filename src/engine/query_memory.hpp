#pragma once

#include <cstdint>

struct _duckdb_connection;

namespace xduckdb::engine {

// 把 Query/Task 的算子中间状态额度设置到单个 DuckDB Connection。
// 该额度是 Connection/ClientContext 级合同，只约束排序、哈希表、窗口等
// 会读取 GetOperatorMemoryLimit() 的 DuckDB 算子，不替代实例 memory_limit、
// Exchange Page 预算或进程 RSS/cgroup 核算。
void apply_connection_operator_memory_limit(_duckdb_connection* connection, std::uint64_t bytes);

}
