#pragma once

#include <filesystem>
#include <string>

struct _duckdb_database;

namespace xduckdb::server {

class TrinoNode;

// 回放监听回环地址，注册模式使用显式配置的 Worker 地址。
int serve_local(_duckdb_database* database, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix);

}
