#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <signal.h>
#include <string>

#include "task/split_queue.hpp"

struct _duckdb_database;

namespace xduckdb::engine {
class DuckDBMemoryBudget;
}

namespace xduckdb::server {

class TrinoNode;

inline constexpr std::size_t default_active_tasks = 16;
inline constexpr std::size_t retained_task_limit = 4096;
inline constexpr std::size_t max_hash_output_buffer_bytes = 16 * 1024 * 1024;
inline constexpr std::chrono::seconds default_control_lease_timeout{120};

struct ShutdownConfig {
    // 停机信号集合、在途 Task 排空期限和 HTTP/调度资源清理宽限。
    sigset_t signals;
    std::chrono::seconds grace;
    std::chrono::seconds drain_timeout;
};

// 启动入站 HTTP/HTTPS 服务并阻塞到停机流程完成。
// node 为空时运行本地回放模式，Task ID 固定为 local 且不启用内部认证；
// node 非空时启用 Trino 注册模式、内部 JWT 和 Exchange peer 校验。
// allocation 由 main 持有并在 serve_local 返回后释放，HTTP、调度和计算线程
// 只通过 DuckDB 分配器使用该预算，不能保存 allocation 指针跨越进程停机。
int serve_local(_duckdb_database* database, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix,
                std::uint64_t exchange_memory_bytes, std::uint64_t query_memory_bytes,
                std::size_t active_task_limit, std::size_t exchange_request_bytes,
                std::size_t hash_output_buffer_bytes, const ShutdownConfig& shutdown,
                std::chrono::seconds control_lease_timeout,
                const engine::DuckDBMemoryBudget* allocation,
                bool scan_aggregation, bool final_aggregation, bool join_pipeline, bool exchange_prefetch,
                task::SplitQueueLimits split_queue_limits, std::size_t compute_threads);

}
