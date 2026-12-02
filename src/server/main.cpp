#include "server/local_worker.hpp"
#include "server/trino_node.hpp"

#include "duckdb.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>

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

std::string environment(const char* name)
{
    const auto value = std::getenv(name);
    return value ? value : "";
}

std::string sql_string(std::string_view input)
{
    std::string quoted = "'";
    for (const auto c : input) {
        if (c == '\'') {
            quoted += '\'';
        }
        quoted += c;
    }
    return quoted + '\'';
}

void configure_s3(duckdb_database database, const std::string& prefix)
{
    const auto path = std::filesystem::path(environment("XDUCKDB_HTTPFS_EXTENSION"));
    const auto s3_endpoint = environment("XDUCKDB_S3_ENDPOINT");
    const auto access_key = environment("AWS_ACCESS_KEY_ID");
    const auto secret_key = environment("AWS_SECRET_ACCESS_KEY");
    const auto session_token = environment("AWS_SESSION_TOKEN");
    const auto region = environment("AWS_REGION");
    const auto ssl = environment("XDUCKDB_S3_USE_SSL");
    if (prefix.compare(0, 5, "s3://") != 0 || prefix.size() <= 6 || prefix.back() != '/' ||
        prefix.find_first_of("?#%*[]\\") != std::string::npos || prefix[5] == '/' ||
        !path.is_absolute() || !std::filesystem::is_regular_file(path) ||
        s3_endpoint.empty() || s3_endpoint.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:") != std::string::npos ||
        access_key.empty() || secret_key.empty() || region.empty() || (ssl != "" && ssl != "false" && ssl != "true")) {
        throw std::invalid_argument("Expected an S3 warehouse prefix, local signed httpfs extension, endpoint, region and deployment credentials");
    }
    auto secret = "CREATE TEMPORARY SECRET xduckdb_warehouse (TYPE s3, PROVIDER config, KEY_ID " +
        sql_string(access_key) + ", SECRET " + sql_string(secret_key) + ", REGION " + sql_string(region) +
        ", SCOPE " + sql_string(prefix) + ", URL_STYLE 'path', ENDPOINT " + sql_string(s3_endpoint) +
        ", USE_SSL " + (ssl == "false" ? "false" : "true");
    if (!session_token.empty()) {
        secret += ", SESSION_TOKEN " + sql_string(session_token);
    }
    secret += ')';
    duckdb_connection connection = nullptr;
    duckdb_result result{};
    if (duckdb_connect(database, &connection) != DuckDBSuccess) {
        throw std::runtime_error("Could not open DuckDB for S3 initialization");
    }
    const auto load = "LOAD " + sql_string(path.string());
    auto result_code = duckdb_query(connection, load.c_str(), &result);
    duckdb_destroy_result(&result);
    if (result_code == DuckDBSuccess) {
        result_code = duckdb_query(connection, secret.c_str(), &result);
        duckdb_destroy_result(&result);
    }
    duckdb_disconnect(&connection);
    if (result_code != DuckDBSuccess) {
        throw std::runtime_error("Could not load signed DuckDB httpfs or initialize the scoped S3 credential");
    }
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
    duckdb_config config = nullptr;
    int status = 1;
    try {
        const int port = parse_port(argv[1]);
        std::optional<xduckdb::server::TrinoNode> node;
        if (argc == 7) {
            const auto secret = std::getenv("XDUCKDB_TRINO_SHARED_SECRET");
            auto coordinator = environment("XDUCKDB_COORDINATOR_HOST");
            auto worker = environment("XDUCKDB_WORKER_HOST");
            const auto peers = environment("XDUCKDB_EXCHANGE_PEERS");
            xduckdb::server::TlsConfig tls{environment("XDUCKDB_TLS_CERTIFICATE"),
                environment("XDUCKDB_TLS_PRIVATE_KEY"), environment("XDUCKDB_TLS_CA")};
            for (const auto& file : {tls.certificate, tls.private_key, tls.ca}) {
                if (!file.empty() && !std::filesystem::is_regular_file(file)) {
                    throw std::invalid_argument("TLS configuration must refer to existing PEM files");
                }
            }
            if (!worker.empty() && worker != "127.0.0.1" && (port == 0 || peers.empty())) {
                throw std::invalid_argument("A non-loopback Worker requires a fixed port and explicit exchange peers");
            }
            node.emplace(parse_port(argv[4]), argv[5], argv[6], secret ? secret : "",
                         coordinator.empty() ? "127.0.0.1" : coordinator,
                         worker.empty() ? "127.0.0.1" : worker, peers, std::move(tls));
        }
        if (duckdb_create_config(&config) != DuckDBSuccess ||
            duckdb_set_config(config, "autoinstall_known_extensions", "false") != DuckDBSuccess ||
            duckdb_set_config(config, "autoload_known_extensions", "false") != DuckDBSuccess ||
            (node && duckdb_set_config(config, "memory_limit", "256MiB") != DuckDBSuccess) ||
            duckdb_set_config(config, "threads", "1") != DuckDBSuccess ||
            duckdb_open_ext(nullptr, &database, config, nullptr) != DuckDBSuccess) {
            throw std::runtime_error("Could not start DuckDB");
        }
        const auto s3_prefix = environment("XDUCKDB_S3_PREFIX");
        if (!s3_prefix.empty()) {
            configure_s3(database, s3_prefix);
        }
        status = xduckdb::server::serve_local(database, argv[2], argv[3], port, node ? &*node : nullptr, s3_prefix);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    duckdb_close(&database);
    duckdb_destroy_config(&config);
    return status;
}
