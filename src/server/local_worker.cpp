#include "server/local_worker.hpp"

#include "duckdb.hpp"
#include "httplib.hpp"
#include "protocol/bigint_page.hpp"
#include "task/scan_task.hpp"

#include <algorithm>
#include <charconv>
#include <iostream>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>

namespace xduckdb::server {
namespace {

using namespace duckdb_httplib;
using task::ScanState;
constexpr std::size_t result_limit = 1024 * 1024;

const char* state_name(ScanState state)
{
    switch (state) {
        case ScanState::waiting_for_input:
        case ScanState::running:
        case ScanState::blocked_on_output:
            return "RUNNING";
        case ScanState::draining:
            return "FLUSHING";
        case ScanState::finished:
            return "FINISHED";
        case ScanState::canceled:
            return "CANCELED";
        case ScanState::failed:
            return "FAILED";
    }
    throw std::logic_error("Unknown local task state");
}

void progress(task::ScanTask& scan)
{
    for (int step = 0; step < 64 && scan.step() == ScanState::running; ++step) {
    }
}

std::size_t response_limit(const Request& request)
{
    if (!request.has_header("X-Trino-Max-Size")) {
        return result_limit;
    }
    std::istringstream input(request.get_header_value("X-Trino-Max-Size"));
    double quantity;
    std::string unit;
    std::string extra;
    if (!(input >> quantity >> unit) || !(quantity > 0) || (input >> extra)) {
        throw std::invalid_argument("Invalid Trino result request size");
    }
    double multiplier;
    if (unit == "B") {
        multiplier = 1;
    } else if (unit == "kB" || unit == "KB") {
        multiplier = 1024;
    } else if (unit == "MB") {
        multiplier = 1024 * 1024;
    } else {
        throw std::invalid_argument("Unsupported Trino result request size unit");
    }
    return static_cast<std::size_t>(std::min(quantity * multiplier, double(result_limit)));
}

void respond_state(const task::ScanTask& scan, Response& response)
{
    // 回放状态接口。完整 TaskInfo/TaskStatus 需要通过原版 Java codec 对照。
    response.set_content(std::string("{\"state\":\"") + state_name(scan.state()) + "\"}", "application/json");
}

std::uint64_t request_token(const Request& request)
{
    const auto& source = request.path_params.at("token");
    std::uint64_t value = 0;
    const auto* end = source.data() + source.size();
    const auto converted = std::from_chars(source.data(), end, value);
    if (converted.ec != std::errc{} || converted.ptr != end || value > INT64_MAX) {
        throw std::invalid_argument("Invalid Trino result token");
    }
    return value;
}

}

int serve_local(_duckdb_connection* connection, std::string catalog_id,
                std::filesystem::path warehouse, int port)
{
    Server server;
    server.set_payload_max_length(1024 * 1024);
    server.set_read_timeout(5);
    server.set_write_timeout(5);
    server.new_task_queue = [] { return new ThreadPool(4, 4, 16); };
    std::unique_ptr<task::ScanTask> scan;
    std::mutex mutex;
    std::mt19937_64 random(std::random_device{}());
    const auto instance_id = std::to_string(std::uniform_int_distribution<std::int64_t>(1)(random));

    server.set_exception_handler([](const Request&, Response& response, std::exception_ptr exception) {
        try {
            std::rethrow_exception(exception);
        } catch (const std::invalid_argument& error) {
            response.status = 400;
            response.set_content(error.what(), "text/plain");
        } catch (const std::out_of_range&) {
            response.status = 400;
            response.set_content("Invalid Trino result token", "text/plain");
        } catch (...) {
            response.status = 500;
            response.set_content("Task execution failed", "text/plain");
        }
    });
    server.Post("/v1/task/local", [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        protocol::require_single_output_buffer(request.body);
        if (!scan) {
            scan = std::make_unique<task::ScanTask>(connection, catalog_id, warehouse, request.body, result_limit);
        } else {
            scan->update(request.body);
        }
        progress(*scan);
        respond_state(*scan, response);
    });
    server.Get("/v1/task/local/status", [&](const Request&, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!scan) {
            response.status = 404;
            return;
        }
        progress(*scan);
        respond_state(*scan, response);
    });
    server.Get("/v1/task/local/results/0/:token", [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!scan) {
            response.status = 404;
            return;
        }
        const auto maximum = response_limit(request);
        const auto token = request_token(request);
        auto result = scan->results(token, maximum);
        if (result.pages.empty() && !result.complete && result.token == token) {
            progress(*scan);
            result = scan->results(token, maximum);
        }
        response.set_header("X-Trino-Task-Instance-Id", instance_id);
        response.set_header("X-Trino-Page-Sequence-Id", std::to_string(result.token));
        response.set_header("X-Trino-Page-End-Sequence-Id", std::to_string(result.next_token));
        response.set_header("X-Trino-Buffer-Complete", result.complete ? "true" : "false");
        response.set_header("X-Trino-Task-Failed", scan->state() == ScanState::failed ? "true" : "false");
        response.status = result.pages.empty() ? 204 : 200;
        if (!result.pages.empty()) {
            response.set_content(protocol::frame_serialized_pages(result.pages), "application/x-trino-pages");
        }
    });
    server.Get("/v1/task/local/results/0/:token/acknowledge", [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!scan) {
            response.status = 404;
            return;
        }
        scan->acknowledge(request_token(request));
        progress(*scan);
        response.status = 200;
    });
    server.Delete("/v1/task/local/results/0", [&](const Request&, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (scan) {
            scan->finish_results();
        }
        response.status = 204;
    });
    server.Delete("/v1/task/local", [&](const Request&, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!scan) {
            response.status = 404;
            return;
        }
        scan->cancel();
        respond_state(*scan, response);
    });

    if (port == 0) {
        port = server.bind_to_any_port("127.0.0.1");
        if (port < 1) {
            return 1;
        }
    } else if (!server.bind_to_port("127.0.0.1", port)) {
        return 1;
    }
    std::cout << port << std::endl;
    return server.listen_after_bind() ? 0 : 1;
}

}
