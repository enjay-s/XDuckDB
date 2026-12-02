#include "server/local_worker.hpp"
#include "server/trino_node.hpp"

#include "duckdb.h"

#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>

namespace {

int parse_port(const char* input)
{
    std::size_t consumed = 0;
    const int port = std::stoi(input, &consumed);
    if (input[consumed] != '\0' || port < 0 || port > 65535) {
        throw std::invalid_argument("Invalid port");
    }
    return port;
}

}

int main(int argc, char** argv)
{
    if (argc != 4 && argc != 7) {
        std::cerr << "Usage: xduckdb-local-worker <port or 0> <Iceberg catalog ID> <local fixture warehouse>"
                     " [<coordinator port> <node ID> <environment>]\n";
        return 2;
    }
    duckdb_database database = nullptr;
    duckdb_connection connection = nullptr;
    duckdb_config config = nullptr;
    int status = 1;
    try {
        const int port = parse_port(argv[1]);
        std::optional<xduckdb::server::TrinoNode> node;
        if (argc == 7) {
            const auto secret = std::getenv("XDUCKDB_TRINO_SHARED_SECRET");
            node.emplace(parse_port(argv[4]), argv[5], argv[6], secret ? secret : "");
        }
        if (duckdb_create_config(&config) != DuckDBSuccess ||
            duckdb_set_config(config, "autoinstall_known_extensions", "false") != DuckDBSuccess ||
            duckdb_set_config(config, "autoload_known_extensions", "false") != DuckDBSuccess ||
            (node && duckdb_set_config(config, "memory_limit", "256MiB") != DuckDBSuccess) ||
            duckdb_set_config(config, "threads", "1") != DuckDBSuccess ||
            duckdb_open_ext(nullptr, &database, config, nullptr) != DuckDBSuccess ||
            duckdb_connect(database, &connection) != DuckDBSuccess) {
            throw std::runtime_error("Could not start DuckDB");
        }
        status = xduckdb::server::serve_local(connection, argv[2], argv[3], port, node ? &*node : nullptr);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    duckdb_disconnect(&connection);
    duckdb_close(&database);
    duckdb_destroy_config(&config);
    return status;
}
