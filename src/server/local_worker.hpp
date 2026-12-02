#pragma once

#include "iceberg/parquet_scan.hpp"

#include <filesystem>
#include <string>

namespace xduckdb::server {

class TrinoNode;

// 本机协议回放入口，仅监听回环地址。由调用方独占 DuckDB 连接和 fixture 目录。
int serve_local(_duckdb_connection* connection, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node);

}
