#pragma once

#include <filesystem>
#include <string>

struct _duckdb_database;

namespace xduckdb::server {

class TrinoNode;

// 本机协议回放和原版 Coordinator 对接入口，仅监听回环地址。
int serve_local(_duckdb_database* database, std::string catalog_id,
                std::filesystem::path warehouse, int port, const TrinoNode* node, const std::string& s3_prefix);

}
