#include "exchange/direct_exchange_client.hpp"
#include "exchange/upstream_task_failure.hpp"

#include "httplib.hpp"
#include "protocol/result_http.hpp"
#include "server/trino_node.hpp"
#include "yyjson.hpp"

namespace xduckdb::exchange {
namespace {

using namespace duckdb_httplib_openssl;

// 瞬时状态只说明本次 GET 没有取得可消费 Page。调用方必须保留原 token 和 instance，
// 由 ScanTask 按 25 ms 左右的退避重试；连续无进展计时由 Task 层维护。
// 这些状态表示传输瞬时失败或上游暂时不可用；调用方保留 token 并按 Task 退避策略重试。
bool transient_page_status(int status)
{
    return status == 408 || status == 429 || status == 502 || status == 503 || status == 504;
}

// 把一次失败压缩成不含地址、query、实例或响应正文的可观测原因；空响应对应连接层错误。
// 返回的 retry_reason 只进入 Task 脱敏诊断，不用于决定协议分支。
// instance 仅在响应头给出新的生产者实例时由调用链更新；空字符串表示沿用旧实例。
task::RemoteFetch retry_request(const char* operation, const Result& response, std::string instance = {})
{
    // 只保留固定的操作名和传输类别，避免把请求地址或响应正文带入 QueryInfo。
    auto reason = response ? "HTTP " + std::to_string(response->status) : to_string(response.error());
    return {std::nullopt, std::string(operation) + ": " + reason, std::move(instance)};
}

// 读取生产者状态并抽取已验证的错误分类，避免把上游完整失败报文透传到本节点日志。
// Task ID、实例和终态必须同时匹配；未匹配或错误码未知时收敛为通用 producer failure。
// 本函数只抛出带稳定分类的异常，不返回“是否失败”的模糊布尔值；这样 fetch_remote()
// 可以在正常 Page 路径和终态错误路径之间保持单一的异常收敛合同。
void report_producer_failure(std::string_view body, const std::string& producer, std::string_view instance)
{
    using namespace duckdb_yyjson;
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> info(
        yyjson_read(body.data(), body.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    const auto root = info ? yyjson_doc_get_root(info.get()) : nullptr;
    const auto id = yyjson_obj_get(root, "taskInstanceId");
    const auto state = yyjson_obj_get(root, "state");
    const auto first_failure = yyjson_arr_get_first(yyjson_obj_get(root, "failures"));
    const auto failure_message = yyjson_get_str(yyjson_obj_get(first_failure, "message"));
    const bool same_instance = (yyjson_is_uint(id) && std::to_string(yyjson_get_uint(id)) == instance) ||
                               (yyjson_is_sint(id) && std::to_string(yyjson_get_sint(id)) == instance);
    if (same_instance && yyjson_equals_str(yyjson_obj_get(root, "taskId"), producer.c_str()) &&
        (yyjson_equals_str(state, "FAILED") || yyjson_equals_str(state, "FAILING"))) {
        const auto error = yyjson_obj_get(first_failure, "errorCode");
        const auto name = yyjson_obj_get(error, "name");
        if (yyjson_equals_str(name, "NUMERIC_VALUE_OUT_OF_RANGE")) {
            throw std::overflow_error("Trino upstream numeric overflow");
        }
        if (yyjson_equals_str(name, "DIVISION_BY_ZERO")) {
            throw std::domain_error("Trino upstream division by zero");
        }
        if (yyjson_equals_str(name, "REMOTE_TASK_ERROR")) {
            const auto detail = failure_message && *failure_message ? failure_message : "Trino upstream task failed";
            throw UpstreamTaskFailure("REMOTE_TASK_ERROR", detail);
        }
        // 下游 Task 的失败状态可能先到达 Coordinator。保留已核验的资源错误码，消息由本地生成。
        if (yyjson_equals_str(yyjson_obj_get(error, "type"), "INSUFFICIENT_RESOURCES")) {
            const auto code = yyjson_obj_get(error, "code");
            using Kind = task::ResourceLimitExceeded::Kind;
            if (yyjson_is_uint(code) && yyjson_get_uint(code) == 131079 && yyjson_equals_str(name, "EXCEEDED_LOCAL_MEMORY_LIMIT")) {
                throw task::ResourceLimitExceeded("Trino upstream task exceeded its per-node memory limit", Kind::upstream_memory);
            }
            if (yyjson_is_uint(code) && yyjson_get_uint(code) == 131078 && yyjson_equals_str(name, "EXCEEDED_SPILL_LIMIT")) {
                throw task::ResourceLimitExceeded("Trino upstream task exceeded its spill limit", Kind::upstream_spill);
            }
        }
    }
    throw std::runtime_error("Trino RemoteSource producer failed");
}

}

task::RemoteFetch fetch_remote(const server::TrinoNode& node, const protocol::RemoteSplit& split,
                               std::uint64_t token, std::string_view previous_instance, std::size_t request_bytes)
{
    // 本函数同步执行一次有界 GET，不持有 Task 状态锁。body 先限制累计大小，再交给调用方。
    // 函数返回的 RemotePage.body 拥有独立内存；调用方在 state_lock 外把它移入
    // RemotePageStream，随后才推进 token。任何协议或身份错误都抛异常，不返回伪 Page。
    if (!node.allows_exchange(split.host, split.port)) {
        throw std::invalid_argument("RemoteSource endpoint is outside the configured exchange peers");
    }
    if (split.tls != node.uses_tls()) {
        throw std::invalid_argument("RemoteSource scheme differs from the configured transport");
    }
    Client producer(node.endpoint(split.host, split.port));
    if (node.uses_tls()) {
        producer.set_ca_cert_path(node.tls().ca);
        producer.enable_system_ca(false);
    }
    producer.set_connection_timeout(0, 250000);
    producer.set_read_timeout(1);
    producer.set_write_timeout(1);
    const auto path = "/v1/task/" + split.producer + "/results/" + std::to_string(split.buffer);
    const Headers headers{{"X-Trino-Internal-Bearer", node.token()},
                          {"X-Trino-Max-Size", std::to_string(request_bytes) + 'B'}};
    std::string body;
    bool oversized = false;
    const auto response = producer.Get(path + "/" + std::to_string(token), headers, [&](const char* data, std::size_t size) {
        constexpr auto limit = protocol::max_result_response_bytes;
        if (size > limit - body.size()) {
            oversized = true;
            return false;
        }
        body.append(data, size);
        return true;
    });
    if (oversized) {
        throw std::runtime_error("Trino RemoteSource response exceeds the byte limit");
    }
    if (!response && (response.error() == Error::SSLLoadingCerts || response.error() == Error::SSLServerVerification ||
                      response.error() == Error::SSLServerHostnameVerification)) {
        throw std::runtime_error("Trino RemoteSource TLS identity could not be verified");
    }
    if (!response || transient_page_status(response->status)) {
        return retry_request("page GET", response);
    }
    if (response->status != 200 && response->status != 204) {
        throw std::runtime_error("Trino RemoteSource returned an unexpected HTTP status");
    }
    const auto instance = response->get_header_value("X-Trino-Task-Instance-Id");
    const auto current = protocol::page_token(response->get_header_value("X-Trino-Page-Sequence-Id"));
    const auto next = protocol::page_token(response->get_header_value("X-Trino-Page-End-Sequence-Id"));
    const auto complete = response->get_header_value("X-Trino-Buffer-Complete");
    const auto failed = response->get_header_value("X-Trino-Task-Failed");
    if (instance.empty() || (!previous_instance.empty() && previous_instance != instance) ||
        next < current || (complete != "true" && complete != "false") ||
        (failed != "true" && failed != "false")) {
        throw std::runtime_error("Invalid Trino RemoteSource response");
    }
    // Trino 484 的 HttpPageBufferClient 先处理 Task-Failed，再核对请求 token。生产者因资源
    // 限制失败时可能已经释放 retained pages，响应水位停在隐式 ACK 到达前；此时请求 token
    // 可以大于响应 current token。权威错误以随后的 TaskStatus 为准，不能让 token 校验覆盖它。
    if (failed != "true" && current != token) {
        throw std::runtime_error("Invalid Trino RemoteSource response");
    }
    if (failed == "true") {
        std::string task_status;
        bool status_oversized = false;
        const auto status = producer.Get("/v1/task/" + split.producer + "/status", headers,
                                         [&](const char* data, std::size_t size) {
            constexpr std::size_t max_status_bytes = 64 * 1024;
            if (size > max_status_bytes - task_status.size()) {
                status_oversized = true;
                return false;
            }
            task_status.append(data, size);
            return true;
        });
        if (status_oversized) {
            throw std::runtime_error("Trino RemoteSource TaskStatus exceeds the byte limit");
        }
        if (!status || transient_page_status(status->status)) {
            return retry_request("task status GET", status, instance);
        }
        if (status->status == 200) {
            report_producer_failure(task_status, split.producer, instance);
        }
        throw std::runtime_error("Trino RemoteSource producer failed");
    }
    if (response->status == 200) {
        if (response->get_header_value("Content-Type") != "application/x-trino-pages") {
            throw std::runtime_error("Invalid Trino RemoteSource page response");
        }
    }
    if ((response->status == 200 && (body.empty() || next == current || complete == "true")) ||
        (response->status == 204 && (!body.empty() || next != current))) {
        throw std::runtime_error("Trino RemoteSource status differs from the page response");
    }
    // 下一次 GET 隐式确认已消费的前缀。读到 EOS 后尝试删除上游缓冲；503 按可重试处理，
    // 因为上游可能仍在排空，不能把关闭失败误判成页数据错误。
    if (complete == "true") {
        const auto closed = producer.Delete(path, headers);
        if (!closed || closed->status == 503) {
            return retry_request("buffer DELETE", closed);
        }
        if (closed->status != 204) {
            throw std::runtime_error("Could not close completed Trino RemoteSource");
        }
    }
    return {task::RemotePage{instance, next, complete == "true", std::move(body)}, {}};
}

}
