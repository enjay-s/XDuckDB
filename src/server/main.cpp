#include "server/local_worker.hpp"
#include "server/trino_node.hpp"
#include "engine/duckdb_memory.hpp"
#include "protocol/result_http.hpp"
#include "task/split_queue.hpp"

#include "duckdb.h"

#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <pthread.h>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace {

// 解析监听端口。0 表示由操作系统分配，其余值必须落在合法 TCP 端口范围内。
int parse_port(const char* input)
{
    std::size_t consumed = 0;
    const int port = std::stoi(input, &consumed);
    if (input[consumed] != '\0' || port < 0 || port > 65535) {
        throw std::invalid_argument("Invalid port");
    }
    return port;
}

// 读取可选环境变量；未设置与显式空值都返回空字符串，由调用方决定默认语义。
std::string environment(const char* name)
{
    const auto value = std::getenv(name);
    return value ? value : "";
}

// 解析严格布尔开关，只接受空值（false）、true 和 false，避免模糊字符串被误当作开启。
bool boolean_setting(const char* name)
{
    const auto input = environment(name);
    if (input.empty() || input == "false") return false;
    if (input == "true") return true;
    throw std::invalid_argument(std::string(name) + " must be true or false");
}

// 解析正整数配置；未设置时使用 fallback，显式 0、溢出或超过 maximum 都作为启动配置错误拒绝。
std::uint64_t positive_setting(const char* name, std::uint64_t fallback, std::uint64_t maximum,
                               const char* constraint)
{
    const auto input = environment(name);
    if (input.empty()) {
        return fallback;
    }
    std::uint64_t value = 0;
    const auto end = input.data() + input.size();
    const auto parsed = std::from_chars(input.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value == 0 || value > maximum) {
        throw std::invalid_argument(std::string(name) + constraint);
    }
    return value;
}

// 解析允许为零的容量配置。零表示关闭对应限制，因此不能复用拒绝零值的正整数解析器。
std::uint64_t capacity_setting(const char* name, std::uint64_t fallback, std::uint64_t maximum,
                                const char* constraint)
{
    const auto input = environment(name);
    if (input.empty()) {
        return fallback;
    }
    std::uint64_t value = 0;
    const auto end = input.data() + input.size();
    const auto parsed = std::from_chars(input.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value > maximum) {
        throw std::invalid_argument(std::string(name) + constraint);
    }
    return value;
}

// 将外部配置值安全转义为 DuckDB SQL 字符串字面量；当前只处理单引号，调用方不得传入 SQL 片段。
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

// 加载本地签名 httpfs 扩展并创建限定 S3 prefix 的临时凭据。密钥只进入 DuckDB 临时状态，不写入日志或命令行。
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

// 通过运行期 SET 同步 DuckDB 实例和 BufferManager 的溢写目录上限；启动配置本身不能可靠更新后者。
void configure_spill(duckdb_database database, std::uint64_t bytes)
{
    // 固定版本打开实例时未将启动配置的溢写额度同步到 BufferManager。运行期 SET 会同步两处。
    const auto sql = "SET GLOBAL max_temp_directory_size = '" + std::to_string(bytes) + "B'";
    duckdb_connection connection = nullptr;
    if (duckdb_connect(database, &connection) != DuckDBSuccess) {
        throw std::runtime_error("Could not open DuckDB to set the spill limit");
    }
    duckdb_result result{};
    const auto status = duckdb_query(connection, sql.c_str(), &result);
    duckdb_destroy_result(&result);
    duckdb_disconnect(&connection);
    if (status != DuckDBSuccess) throw std::runtime_error("Could not set the DuckDB spill limit");
}

}

// 进程入口负责解析参数、建立信号屏蔽、加载 DuckDB/配置和 TrinoNode，再阻塞运行 HTTP 服务。
// 返回非零只表示启动或停机失败；运行期 Task 错误由 Task 状态和错误码承载，不直接终止整个 Worker。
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
        xduckdb::server::ShutdownConfig shutdown{
            {}, std::chrono::seconds(positive_setting("XDUCKDB_SHUTDOWN_GRACE_SECONDS", 12, 3600,
                                                      " must be an integer from 1 to 3600")),
            std::chrono::seconds(positive_setting("XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS", 30, 3600,
                                                  " must be an integer from 1 to 3600"))};
        sigemptyset(&shutdown.signals);
        sigaddset(&shutdown.signals, SIGTERM);
        sigaddset(&shutdown.signals, SIGINT);
        // DuckDB 与 HTTP 线程继承信号屏蔽，由生命周期线程同步处理停机。
        if (const auto error = pthread_sigmask(SIG_BLOCK, &shutdown.signals, nullptr)) {
            throw std::system_error(error, std::generic_category(), "Could not block shutdown signals");
        }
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
        const auto memory_bytes = positive_setting("XDUCKDB_DUCKDB_MEMORY_BYTES", 256 * 1024 * 1024,
                                                  INT64_MAX, " must be a positive byte count");
        const auto allocation_bytes = positive_setting("XDUCKDB_DUCKDB_ALLOCATION_BYTES", 0,
                                                       INT64_MAX, " must be a positive byte count");
        const auto exchange_memory_bytes = positive_setting("XDUCKDB_EXCHANGE_MEMORY_BYTES", memory_bytes,
                                                          INT64_MAX, " must be a positive byte count");
        const auto query_memory_bytes = positive_setting("XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES", exchange_memory_bytes,
                                                        exchange_memory_bytes, " must be positive and at most the Exchange pool size");
        const auto active_task_limit = positive_setting("XDUCKDB_MAX_ACTIVE_TASKS",
                                                        xduckdb::server::default_active_tasks,
                                                        xduckdb::server::retained_task_limit,
                                                        " must be an integer from 1 to 4096");
        const auto control_lease_timeout = std::chrono::seconds(capacity_setting(
            "XDUCKDB_TASK_CONTROL_LEASE_TIMEOUT_SECONDS",
            static_cast<std::uint64_t>(xduckdb::server::default_control_lease_timeout.count()),
            86400, " must be an integer from 0 to 86400"));
        const auto exchange_request_bytes = positive_setting("XDUCKDB_EXCHANGE_REQUEST_BYTES",
            xduckdb::protocol::default_exchange_request_bytes, xduckdb::protocol::result_buffer_bytes,
            " must be an integer from 1 to 1048576");
        const auto hash_output_buffer_bytes = positive_setting("XDUCKDB_HASH_OUTPUT_BUFFER_BYTES",
            xduckdb::protocol::result_buffer_bytes, xduckdb::server::max_hash_output_buffer_bytes,
            " must be an integer from 1048576 to 16777216");
        if (hash_output_buffer_bytes < xduckdb::protocol::result_buffer_bytes) {
            throw std::invalid_argument("XDUCKDB_HASH_OUTPUT_BUFFER_BYTES must be an integer from 1048576 to 16777216");
        }
        const auto spill_bytes = positive_setting("XDUCKDB_DUCKDB_SPILL_BYTES", 2ULL * 1024 * 1024 * 1024,
                                                 INT64_MAX, " must be a positive byte count");
        const auto split_queue_limits = xduckdb::task::SplitQueueLimits{
            static_cast<std::size_t>(capacity_setting(
                "XDUCKDB_MAX_PENDING_SPLITS_PER_TASK", 100000, 1000000,
                " must be an integer from 0 to 1000000")),
            static_cast<std::size_t>(capacity_setting(
                "XDUCKDB_MAX_TRACKED_SPLITS_PER_TASK", 1000000, 10000000,
                " must be an integer from 0 to 10000000")),
            capacity_setting("XDUCKDB_MAX_PENDING_SPLIT_METADATA_BYTES", 64ULL * 1024 * 1024,
                             INT64_MAX, " must be an integer from 0 to INT64_MAX"),
            capacity_setting("XDUCKDB_MAX_TRACKED_SPLIT_METADATA_BYTES", 256ULL * 1024 * 1024,
                             INT64_MAX, " must be an integer from 0 to INT64_MAX")};
        // DuckDB 线程池由整个实例共享，Compute 线程负责推进不同 Task。
        const auto threads = std::to_string(positive_setting("XDUCKDB_DUCKDB_THREADS", 2, 64,
                                                             " must be an integer from 1 to 64"));
        const auto compute_threads = positive_setting("XDUCKDB_COMPUTE_THREADS", 2, 64,
                                                      " must be an integer from 1 to 64");
        const auto async_threads = positive_setting("XDUCKDB_DUCKDB_ASYNC_THREADS", 4, 64,
                                                    " must be an integer from 1 to 64");
        const auto spill_directory = environment("XDUCKDB_DUCKDB_SPILL_DIRECTORY");
        if (!spill_directory.empty() && (!std::filesystem::path(spill_directory).is_absolute() ||
            !std::filesystem::is_directory(spill_directory))) {
            throw std::invalid_argument("XDUCKDB_DUCKDB_SPILL_DIRECTORY must be an existing absolute directory");
        }
        const auto memory = std::to_string(memory_bytes) + "B";
        const auto async = std::to_string(async_threads);
        if (duckdb_create_config(&config) != DuckDBSuccess ||
            duckdb_set_config(config, "autoinstall_known_extensions", "false") != DuckDBSuccess ||
            duckdb_set_config(config, "autoload_known_extensions", "false") != DuckDBSuccess ||
            duckdb_set_config(config, "memory_limit", memory.c_str()) != DuckDBSuccess ||
            (!spill_directory.empty() && duckdb_set_config(config, "temp_directory", spill_directory.c_str()) != DuckDBSuccess) ||
            duckdb_set_config(config, "threads", threads.c_str()) != DuckDBSuccess ||
            duckdb_set_config(config, "async_threads", async.c_str()) != DuckDBSuccess) {
            throw std::runtime_error("Could not configure DuckDB");
        }
        std::shared_ptr<xduckdb::engine::DuckDBMemoryBudget> allocation;
        if (allocation_bytes != 0) {
            allocation = std::make_shared<xduckdb::engine::DuckDBMemoryBudget>(allocation_bytes);
            xduckdb::engine::DuckDBMemoryBudget::install(config, allocation);
        }
        if (duckdb_open_ext(nullptr, &database, config, nullptr) != DuckDBSuccess) {
            throw std::runtime_error("Could not start DuckDB");
        }
        configure_spill(database, spill_bytes);
        const auto s3_prefix = environment("XDUCKDB_S3_PREFIX");
        if (!s3_prefix.empty()) {
            configure_s3(database, s3_prefix);
        }
        status = xduckdb::server::serve_local(database, argv[2], argv[3], port, node ? &*node : nullptr,
                                             s3_prefix, exchange_memory_bytes, query_memory_bytes, active_task_limit, exchange_request_bytes,
                                             hash_output_buffer_bytes, shutdown, control_lease_timeout, allocation.get(),
                                             boolean_setting("XDUCKDB_SCAN_AGGREGATION"),
                                             boolean_setting("XDUCKDB_FINAL_AGGREGATION"),
                                             boolean_setting("XDUCKDB_JOIN_PIPELINE"),
                                             boolean_setting("XDUCKDB_EXCHANGE_PREFETCH"), split_queue_limits, compute_threads);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    duckdb_close(&database);
    duckdb_destroy_config(&config);
    return status;
}
