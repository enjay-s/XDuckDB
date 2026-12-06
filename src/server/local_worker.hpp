#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <signal.h>
#include <string>

struct _duckdb_database;

namespace xduckdb::server {

class TrinoNode;

inline constexpr std::size_t default_active_tasks = 16;
inline constexpr std::size_t retained_task_limit = 4096;

struct ShutdownConfig {
    sigset_t signals;
    std::chrono::seconds grace;
    std::chrono::seconds drain_timeout;
};

// 回放监听回环地址，注册模式使用显式配置的 Worker 地址。
int serve_local(_duckdb_database* database, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix,
                std::uint64_t memory_bytes, std::size_t active_task_limit, std::size_t exchange_request_bytes,
                const ShutdownConfig& shutdown,
                bool scan_aggregation, bool final_aggregation, bool join_pipeline);

}
