#pragma once

#include "task/scan_task.hpp"

namespace xduckdb::server {
class TrinoNode;
}

namespace xduckdb::exchange {

// 暂时无结果时由 Task 调度器使用相同的 token 再次拉取。
task::RemoteFetch fetch_remote(const server::TrinoNode& node, const protocol::RemoteSplit& split,
                               std::uint64_t token, std::string_view previous_instance, std::size_t request_bytes);

}
