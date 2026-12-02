#include "server/local_worker.hpp"

#include "duckdb.h"

#include <iostream>
#include <stdexcept>

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "Usage: xduckdb-local-worker <port or 0> <Iceberg catalog ID> <local fixture warehouse>\n";
        return 2;
    }
    duckdb_database database = nullptr;
    duckdb_connection connection = nullptr;
    duckdb_config config = nullptr;
    int status = 1;
    try {
        std::size_t consumed = 0;
        const int port = std::stoi(argv[1], &consumed);
        if (argv[1][consumed] != '\0' || port < 0 || port > 65535) {
            throw std::invalid_argument("Invalid listen port");
        }
        if (duckdb_create_config(&config) != DuckDBSuccess ||
            duckdb_set_config(config, "autoinstall_known_extensions", "false") != DuckDBSuccess ||
            duckdb_set_config(config, "autoload_known_extensions", "false") != DuckDBSuccess ||
            duckdb_set_config(config, "threads", "1") != DuckDBSuccess ||
            duckdb_open_ext(nullptr, &database, config, nullptr) != DuckDBSuccess ||
            duckdb_connect(database, &connection) != DuckDBSuccess) {
            throw std::runtime_error("Could not start DuckDB");
        }
        status = xduckdb::server::serve_local(connection, argv[2], argv[3], port);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    duckdb_disconnect(&connection);
    duckdb_close(&database);
    duckdb_destroy_config(&config);
    return status;
}
