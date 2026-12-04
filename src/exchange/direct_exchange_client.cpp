#include "exchange/direct_exchange_client.hpp"

#include "httplib.hpp"
#include "protocol/result_http.hpp"
#include "server/trino_node.hpp"
#include "yyjson.hpp"

namespace xduckdb::exchange {
namespace {

using namespace duckdb_httplib_openssl;

bool transient_page_status(int status)
{
    return status == 408 || status == 429 || status == 502 || status == 503 || status == 504;
}

}

std::optional<task::RemotePage> fetch_remote(const server::TrinoNode& node, const protocol::RemoteSplit& split,
                                           std::uint64_t token, std::string_view previous_instance)
{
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
    const Headers headers{{"X-Trino-Internal-Bearer", node.token()}, {"X-Trino-Max-Size", "64kB"}};
    std::string body;
    bool oversized = false;
    const auto response = producer.Get(path + "/" + std::to_string(token), headers, [&](const char* data, std::size_t size) {
        constexpr auto limit = protocol::result_buffer_bytes + 16;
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
        return std::nullopt;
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
        current != token || next < current || (complete != "true" && complete != "false") ||
        (failed != "true" && failed != "false")) {
        throw std::runtime_error("Invalid Trino RemoteSource response");
    }
    if (failed == "true") {
        const auto status = producer.Get("/v1/task/" + split.producer + "/status", headers);
        if (!status || status->status == 503) {
            return std::nullopt;
        }
        using namespace duckdb_yyjson;
        std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> info(
            yyjson_read(status->body.data(), status->body.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
        if (status->status == 200 && info) {
            const auto root = yyjson_doc_get_root(info.get());
            const auto task_instance = yyjson_obj_get(root, "taskInstanceId");
            const auto error = yyjson_obj_get(yyjson_arr_get_first(yyjson_obj_get(root, "failures")), "errorCode");
            if (yyjson_is_uint(task_instance) && std::to_string(yyjson_get_uint(task_instance)) == instance &&
                yyjson_equals_str(yyjson_obj_get(error, "name"), "NUMERIC_VALUE_OUT_OF_RANGE")) {
                throw std::overflow_error("Trino upstream BIGINT sum overflow");
            }
        }
        throw std::runtime_error("Trino RemoteSource producer failed");
    }
    std::vector<protocol::BigintPage> rows;
    if (response->status == 200) {
        if (response->get_header_value("Content-Type") != "application/x-trino-pages") {
            throw std::runtime_error("Invalid Trino RemoteSource page response");
        }
        rows = protocol::decode_bigint_column_pages(body);
    }
    if (next - current != rows.size() || (response->status == 200 && rows.empty()) ||
        (complete == "true" && !rows.empty())) {
        throw std::runtime_error("Trino RemoteSource token differs from the page count");
    }
    // 下一次 GET 隐式确认已消费的前缀。读到 EOS 后释放上游缓冲。
    if (complete == "true") {
        const auto closed = producer.Delete(path, headers);
        if (!closed || closed->status == 503) {
            return std::nullopt;
        }
        if (closed->status != 204) {
            throw std::runtime_error("Could not close completed Trino RemoteSource");
        }
    }
    return task::RemotePage{instance, next, complete == "true", std::move(rows), body.size()};
}

}
