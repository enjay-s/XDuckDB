#include "server/local_worker.hpp"
#include "server/trino_node.hpp"

#include "duckdb.hpp"
#include "httplib.hpp"
#include "protocol/bigint_page.hpp"
#include "task/scan_task.hpp"

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>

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

std::string instant()
{
    const auto timestamp = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&timestamp, &utc);
    std::ostringstream value;
    value << std::put_time(&utc, "%FT%TZ");
    return value.str();
}

struct TaskWire {
    std::string id;
    std::string created;
    std::uint64_t version = 0;
    std::uint64_t buffer_version = 0;
};

std::string task_status(const task::ScanTask& scan, const TaskWire& wire, std::string_view node,
                        int port, std::string_view instance)
{
    std::ostringstream json;
    json << "{\"taskId\":\"" << wire.id << "\",\"taskInstanceId\":" << instance
         << ",\"version\":" << wire.version << ",\"state\":\"" << state_name(scan.state())
         << "\",\"self\":\"http://127.0.0.1:" << port << "/v1/task/" << wire.id
         << "\",\"nodeId\":\"" << node << "\",\"speculative\":false,\"failures\":";
    if (scan.state() == ScanState::failed) {
        json << R"([{"type":"XDuckDBScanFailure","message":"Native Iceberg scan failed","suppressed":[],"stack":[]}])";
    } else {
        json << "[]";
    }
    json << R"(,"queuedPartitionedDrivers":0,"runningPartitionedDrivers":0,"outputBufferStatus":{"outputBuffersVersion":)"
         << wire.buffer_version << R"(,"overutilized":)"
         << (scan.state() == ScanState::blocked_on_output ? "true" : "false")
         << R"(,"exchangeSinkInstanceHandleUpdateRequired":false},"outputDataSize":")" << scan.output_bytes()
         << R"(B","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","memoryReservation":"0B",)"
         << R"("peakMemoryReservation":"0B","revocableMemoryReservation":"0B","fullGcCount":0,"fullGcTime":"0s",)"
         << R"("dynamicFiltersVersion":0,"queuedPartitionedSplitsWeight":0,"runningPartitionedSplitsWeight":0})";
    return json.str();
}

std::string task_info(const task::ScanTask& scan, const TaskWire& wire, std::string_view status)
{
    const auto heartbeat = instant();
    const auto state = scan.state();
    const bool done = state == ScanState::finished || state == ScanState::failed || state == ScanState::canceled;
    const char* buffer_state = "NO_MORE_BUFFERS";
    if (state == ScanState::draining) {
        buffer_state = "FLUSHING";
    } else if (state == ScanState::finished) {
        buffer_state = "FINISHED";
    } else if (state == ScanState::failed) {
        buffer_state = "FAILED";
    } else if (state == ScanState::canceled) {
        buffer_state = "ABORTED";
    }
    std::ostringstream json;
    json << "{\"taskStatus\":" << status << ",\"lastHeartbeat\":\"" << heartbeat
         << R"(","outputBuffers":{"type":"PARTITIONED","state":")" << buffer_state
         << R"(","canAddBuffers":false,"canAddPages":)" << (!done && state != ScanState::draining ? "true" : "false")
         << R"(,"totalBufferedBytes":)" << scan.buffered_bytes() << ",\"totalRowsSent\":" << scan.output_rows()
         << "},\"noMoreSplits\":[";
    // Trino 的计划节点 ID 由数字构成。其余值只影响状态展示。
    if (scan.input_complete() && scan.source().find_first_not_of("0123456789") == std::string::npos) {
        json << '"' << scan.source() << '"';
    }
    json << "],\"stats\":{\"createTime\":\"" << wire.created << '"';
    if (done) {
        json << ",\"endTime\":\"" << heartbeat << '"';
    }
    json << R"(,"elapsedTime":"0s","queuedTime":"0s","userMemoryReservation":"0B","peakUserMemoryReservation":"0B",)"
         << R"("revocableMemoryReservation":"0B","spilledDataSize":"0B","totalScheduledTime":"0s","totalCpuTime":"0s",)"
         << R"("totalBlockedTime":"0s","blockedReasons":[],"physicalInputDataSize":"0B","physicalInputReadTime":"0s",)"
         << R"("internalNetworkInputDataSize":"0B","processedInputDataSize":"0B","inputBlockedTime":"0s","outputDataSize":")"
         << scan.output_bytes() << "B\",\"outputPositions\":" << scan.output_rows()
         << R"(,"outputBlockedTime":"0s","writerInputDataSize":"0B","physicalWrittenDataSize":"0B","fullGcTime":"0s",)"
         << R"("pipelines":[]},"needsPlan":false})";
    return json.str();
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
                std::filesystem::path warehouse, int port, const TrinoNode* node)
{
    Server server;
    server.set_payload_max_length(1024 * 1024);
    server.set_read_timeout(5);
    server.set_write_timeout(5);
    server.set_keep_alive_max_count(1);
    server.new_task_queue = [] { return new ThreadPool(8, 8, 32); };
    std::unique_ptr<task::ScanTask> scan;
    std::mutex mutex;
    std::condition_variable task_updated;
    std::mt19937_64 random(std::random_device{}());
    std::string instance_id;
    TaskWire wire;
    const std::string route = node ? "/v1/task/:task" : "/v1/task/local";
    const auto matches_task = [&](const Request& request) {
        return scan && (!node || wire.id == request.path_params.at("task"));
    };
    const auto respond = [&](Response& response, bool status_only) {
        if (!node) {
            respond_state(*scan, response);
            return;
        }
        auto status = task_status(*scan, wire, node->id(), port, instance_id);
        response.set_content(status_only ? std::move(status) : task_info(*scan, wire, status), "application/json");
    };
    const auto advance = [&] {
        try {
            progress(*scan);
        } catch (...) {
            if (!node) {
                throw;
            }
        }
        ++wire.version;
    };

    if (node) {
        server.Get("/v1/info", [&](const Request&, Response& response) {
            response.set_content(node->info(), "application/json");
        });
        server.Get("/v1/memory", [&](const Request&, Response& response) {
            // 本机协议验证使用 DuckDB 的固定内存预算，暂未接入实时资源统计。
            response.set_content(R"({"availableProcessors":1,"systemCpuLoad":0,"pool":{"maxBytes":268435456,)"
                                 R"("reservedBytes":0,"reservedRevocableBytes":0,"queryMemoryReservations":{},)"
                                 R"("queryMemoryAllocations":{},"taskMemoryReservations":{},"taskMemoryRevocableReservations":{}}})",
                                 "application/json");
        });
        server.set_logger([](const Request& request, const Response& response) {
            if (request.path.rfind("/v1/task/", 0) == 0 && response.status >= 400) {
                std::cerr << request.method << " " << request.path << " returned HTTP " << response.status
                          << ": " << response.body << '\n';
            }
        });
        server.set_pre_routing_handler([&](const Request& request, Response& response) {
            if (request.path == "/v1/info" ||
                node->authenticate(request.get_header_value("X-Trino-Internal-Bearer"))) {
                return Server::HandlerResponse::Unhandled;
            }
            response.status = 401;
            return Server::HandlerResponse::Handled;
        });
    }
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
    server.Post(route, [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto buffer_version = protocol::require_single_output_buffer(request.body);
        if (!matches_task(request)) {
            const auto id = node ? request.path_params.at("task") : std::string("local");
            if (id.size() > 150 || id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz_-.") != std::string::npos) {
                throw std::invalid_argument("Invalid Trino task ID");
            }
            if (scan && scan->state() != ScanState::finished && scan->state() != ScanState::failed &&
                scan->state() != ScanState::canceled) {
                response.status = 503;
                return;
            }
            auto next = std::make_unique<task::ScanTask>(connection, catalog_id, warehouse, request.body, result_limit);
            wire = {id, instant(), 0, buffer_version};
            instance_id = std::to_string(std::uniform_int_distribution<std::int64_t>(1)(random));
            scan = std::move(next);
        } else {
            scan->update(request.body);
            wire.buffer_version = std::max(wire.buffer_version, buffer_version);
        }
        advance();
        respond(response, false);
        task_updated.notify_all();
    });
    const auto get_task = [&](const Request& request, Response& response, bool status_only) {
        std::unique_lock<std::mutex> lock(mutex);
        if (node && !matches_task(request)) {
            task_updated.wait_for(lock, std::chrono::seconds(2), [&] { return matches_task(request); });
        }
        if (!matches_task(request)) {
            response.status = 404;
            return;
        }
        const auto old_version = wire.version;
        advance();
        if (node && status_only && request.get_header_value("X-Trino-Current-Version") == std::to_string(old_version)) {
            // 本机单任务版本先限制空轮询频率，后续接入基于状态变更的等待。
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        respond(response, status_only);
    };
    server.Get(route, [&](const Request& request, Response& response) {
        get_task(request, response, false);
    });
    server.Get(route + "/status", [&](const Request& request, Response& response) {
        get_task(request, response, true);
    });
    server.Get(route + "/results/0/:token", [&](const Request& request, Response& response) {
        std::unique_lock<std::mutex> lock(mutex);
        if (node && !matches_task(request)) {
            task_updated.wait_for(lock, std::chrono::seconds(2), [&] { return matches_task(request); });
        }
        if (!matches_task(request)) {
            response.status = 404;
            return;
        }
        const auto maximum = response_limit(request);
        const auto token = request_token(request);
        auto result = scan->results(token, maximum);
        if (result.pages.empty() && !result.complete && result.token == token) {
            advance();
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
    server.Get(route + "/results/0/:token/acknowledge", [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!matches_task(request)) {
            response.status = 404;
            return;
        }
        scan->acknowledge(request_token(request));
        advance();
        response.status = 200;
    });
    server.Delete(route + "/results/0", [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (matches_task(request)) {
            scan->finish_results();
            ++wire.version;
        }
        response.status = 204;
    });
    server.Delete(route, [&](const Request& request, Response& response) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!matches_task(request)) {
            response.status = 404;
            return;
        }
        scan->cancel();
        ++wire.version;
        respond(response, false);
    });

    if (port == 0) {
        port = server.bind_to_any_port("127.0.0.1");
        if (port < 1) {
            return 1;
        }
    } else if (!server.bind_to_port("127.0.0.1", port)) {
        return 1;
    }
    std::mutex announce_mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::thread announcer;
    if (node) {
        announcer = std::thread([&] {
            std::unique_lock<std::mutex> lock(announce_mutex);
            do {
                lock.unlock();
                try {
                    if (!node->announce(port)) {
                        std::cerr << "Trino 484 rejected or did not receive the node announcement\n";
                    }
                } catch (const std::exception&) {
                    std::cerr << "Trino 484 node announcement failed\n";
                }
                lock.lock();
            } while (!wake.wait_for(lock, std::chrono::seconds(5), [&] { return stopping; }));
        });
    }
    std::cout << port << std::endl;
    const auto listened = server.listen_after_bind();
    if (announcer.joinable()) {
        {
            const std::lock_guard<std::mutex> lock(announce_mutex);
            stopping = true;
        }
        wake.notify_one();
        announcer.join();
    }
    return listened ? 0 : 1;
}

}
