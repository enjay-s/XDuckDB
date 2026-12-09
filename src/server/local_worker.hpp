#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <signal.h>
#include <string>

struct _duckdb_database;

namespace xduckdb::engine {
class DuckDBMemoryBudget;
}

namespace xduckdb::server {

class TrinoNode;

inline constexpr std::size_t default_active_tasks = 16;
inline constexpr std::size_t retained_task_limit = 4096;
inline constexpr std::size_t max_hash_output_buffer_bytes = 16 * 1024 * 1024;

struct ShutdownConfig {
    sigset_t signals;
    std::chrono::seconds grace;
    std::chrono::seconds drain_timeout;
};

// 启动入站 HTTP 服务并阻塞到停机流程完成。
// node 为空时运行本地回放模式，Task ID 固定为 local 且不启用内部认证。
// allocation 由 main 持有，HTTP、调度和计算线程只通过 DuckDB 分配器使用该预算。
int serve_local(_duckdb_database* database, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix,
                std::uint64_t exchange_memory_bytes, std::uint64_t query_memory_bytes,
                std::size_t active_task_limit, std::size_t exchange_request_bytes,
                std::size_t hash_output_buffer_bytes, const ShutdownConfig& shutdown,
                const engine::DuckDBMemoryBudget* allocation,
                bool scan_aggregation, bool final_aggregation, bool join_pipeline, bool exchange_prefetch);

}
