// Trino 484 节点注册、内部 JWT 签发/校验和 Exchange peer 白名单。
// 安全相关比较使用定长 HMAC 和 CRYPTO_memcmp，避免普通字符串比较提前返回。

#include "server/trino_node.hpp"
#include "protocol/ipv4.hpp"

#include "httplib.hpp"
#include "yyjson.hpp"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdint>
#include <memory>
#include <stdexcept>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

namespace xduckdb::server {
namespace {

using namespace duckdb_yyjson;
using Key = std::array<unsigned char, 32>;

// 计算 HMAC-SHA256；OpenSSL 调用失败属于启动或环境错误，不应降级为无认证。
Key hmac(const unsigned char* key, int key_size, std::string_view message)
{
    Key result;
    unsigned size = 0;
    if (!HMAC(EVP_sha256(), key, key_size, reinterpret_cast<const unsigned char*>(message.data()),
              message.size(), result.data(), &size) || size != result.size()) {
        throw std::runtime_error("Could not compute Trino internal authentication signature");
    }
    return result;
}

// 输出无填充 base64url，供 JWT header、claims 和 signature 使用。
std::string base64url(std::string_view raw)
{
    std::string encoded((raw.size() + 2) / 3 * 4 + 1, '\0');
    const auto size = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
                                      reinterpret_cast<const unsigned char*>(raw.data()), raw.size());
    encoded.resize(size);
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    encoded.erase(encoded.find_last_not_of('=') + 1);
    return encoded;
}

// 严格解码 base64url，并重新编码校验规范形式，拒绝非标准填充或字符。
// 返回空串同时表示输入非法或解码结果为空；JWT 解析方会继续要求非空 claims/sub。
std::string decode_base64url(std::string_view value)
{
    if (value.empty() || value.size() % 4 == 1) {
        return {};
    }
    std::string padded(value);
    std::replace(padded.begin(), padded.end(), '-', '+');
    std::replace(padded.begin(), padded.end(), '_', '/');
    const auto padding = (4 - padded.size() % 4) % 4;
    padded.append(padding, '=');
    std::string decoded(padded.size() / 4 * 3, '\0');
    const auto size = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(decoded.data()),
                                      reinterpret_cast<const unsigned char*>(padded.data()), padded.size());
    if (size < 0 || static_cast<std::size_t>(size) < padding) {
        return {};
    }
    decoded.resize(size - padding);
    return base64url(decoded) == value ? decoded : std::string{};
}

// 用派生密钥对 JWT signing input 计算 base64url HMAC。
std::string signature(const Key& key, std::string_view message)
{
    const auto raw = hmac(key.data(), key.size(), message);
    return base64url({reinterpret_cast<const char*>(raw.data()), raw.size()});
}

// 返回 Unix 秒级时间，JWT 过期判断使用系统时钟。
std::uint64_t epoch_seconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

// 校验节点名只含字母、数字、下划线和连字符，并限制长度以避免进入 HTTP 头或日志时失控。
bool node_name(std::string_view name)
{
    return !name.empty() && name.size() <= 100 &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-';
           });
}

}

// 构造注册客户端并解析 Coordinator、Worker、TLS 和 Exchange 白名单；配置无效时拒绝启动。
// 构造函数只保存配置和派生密钥，不发起网络请求；网络注册由 announce() 执行。
// 所有字符串和集合在构造期复制并校验，运行期对象不可变，因此 HTTP 线程、Exchange
// 取页线程和 JWT 校验可以并发读取；key_ 不暴露给调用方，token() 每次生成短期 JWT。
TrinoNode::TrinoNode(int coordinator_port, std::string node_id, std::string environment,
                     std::string_view shared_secret, std::string coordinator_host, std::string worker_host,
                     std::string_view exchange_peers, TlsConfig tls)
    : coordinator_port_(coordinator_port), node_id_(std::move(node_id)), environment_(std::move(environment)),
      coordinator_host_(std::move(coordinator_host)), worker_host_(std::move(worker_host)), tls_(std::move(tls))
{
    if (coordinator_port < 1 || coordinator_port > 65535 || !node_name(node_id_) ||
        !node_name(environment_) || shared_secret.empty() || shared_secret.size() > 4096) {
        throw std::invalid_argument("Invalid Trino coordinator port, node identity, environment or shared secret");
    }
    if (!protocol::valid_ipv4(coordinator_host_) || !protocol::valid_ipv4(worker_host_)) {
        throw std::invalid_argument("Expected numeric IPv4 addresses for Coordinator and Worker");
    }
    if (uses_tls() != !tls_.certificate.empty() || uses_tls() != !tls_.private_key.empty()) {
        throw std::invalid_argument("TLS requires a certificate, private key and CA bundle");
    }
    if (exchange_peers.size() > 4096) {
        throw std::invalid_argument("Exchange peer configuration exceeds the size limit");
    }
    while (!exchange_peers.empty()) {
        const auto comma = exchange_peers.find(',');
        const auto endpoint = exchange_peers.substr(0, comma);
        const auto colon = endpoint.find(':');
        if (colon == std::string_view::npos || !protocol::valid_ipv4(std::string(endpoint.substr(0, colon)))) {
            throw std::invalid_argument("Expected IPv4:port in the exchange peer list");
        }
        int port = 0;
        const auto end = endpoint.data() + endpoint.size();
        const auto parsed = std::from_chars(endpoint.data() + colon + 1, end, port);
        if (parsed.ec != std::errc{} || parsed.ptr != end || port <= 0 || port > 65535 ||
            std::to_string(port) != endpoint.substr(colon + 1)) {
            throw std::invalid_argument("Invalid exchange peer port");
        }
        exchange_peers_.emplace(endpoint);
        if (comma == std::string_view::npos) {
            break;
        }
        exchange_peers.remove_prefix(comma + 1);
        if (exchange_peers.empty()) {
            throw std::invalid_argument("Empty exchange peer endpoint");
        }
    }
    // Trino 484 的 HKDF-SHA256，无显式 salt，输出为一个 SHA-256 块。
    const Key salt{};
    const auto extracted = hmac(salt.data(), salt.size(), shared_secret);
    key_ = hmac(extracted.data(), extracted.size(), "internal-communication\x01");
}

// 生成 6 分钟有效的 HS256 JWT；claims 只包含节点 ID 和过期时间。
// token 不携带权限范围或任务 ID；内部网络边界由共享密钥、TLS 和 Exchange 白名单
// 共同约束。时钟回拨不会延长已签发 token 的有效期，exp 仍按签发时系统时钟计算。
std::string TrinoNode::token() const
{
    const auto claims = "{\"sub\":\"" + node_id_ + "\",\"exp\":" + std::to_string(epoch_seconds() + 360) + "}";
    const auto message = base64url(R"({"alg":"HS256"})") + "." + base64url(claims);
    return message + "." + signature(key_, message);
}

// 校验入站 JWT 的签名、算法、过期时间和非空 sub；任何异常输入都返回 false。
// 签名比较使用定长 CRYPTO_memcmp。解析失败不抛异常，HTTP 层统一映射为 401。
// 这里必须先比较签名再解析 claims，避免对畸形 token 提前抛出异常或形成差异分支。
bool TrinoNode::authenticate(std::string_view jwt) const
{
    if (jwt.size() > 4096) {
        return false;
    }
    const auto header_end = jwt.find('.');
    const auto payload_end = jwt.rfind('.');
    if (header_end == std::string_view::npos || header_end == payload_end) {
        return false;
    }
    const auto actual = jwt.substr(payload_end + 1);
    const auto expected = signature(key_, jwt.substr(0, payload_end));
    if (actual.size() != expected.size() || CRYPTO_memcmp(actual.data(), expected.data(), actual.size()) != 0) {
        return false;
    }
    const auto header = decode_base64url(jwt.substr(0, header_end));
    const auto payload = decode_base64url(jwt.substr(header_end + 1, payload_end - header_end - 1));
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> metadata(
        yyjson_read(header.data(), header.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> claims(
        yyjson_read(payload.data(), payload.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!metadata || !claims ||
        !yyjson_equals_str(yyjson_obj_get(yyjson_doc_get_root(metadata.get()), "alg"), "HS256")) {
        return false;
    }
    const auto root = yyjson_doc_get_root(claims.get());
    const auto exp = yyjson_obj_get(root, "exp");
    const auto sub = yyjson_obj_get(root, "sub");
    return yyjson_is_uint(exp) && yyjson_get_uint(exp) > epoch_seconds() &&
           yyjson_is_str(sub) && yyjson_get_len(sub) > 0;
}

// 向 Coordinator 发送一次性 /v1/announce；2xx 才视为注册成功，超时固定为 2 秒。
// 该调用是启动/注册路径上的同步控制面请求，不在 Task 执行锁内调用；失败由 main
// 或注册重试 owner 决定是否退出，不能把单次失败解释为 Worker 已永久不可注册。
bool TrinoNode::announce(int worker_port) const
{
    duckdb_httplib_openssl::Client coordinator(endpoint(coordinator_host_, coordinator_port_));
    if (uses_tls()) {
        coordinator.set_ca_cert_path(tls_.ca);
        coordinator.enable_system_ca(false);
    }
    coordinator.set_connection_timeout(2);
    coordinator.set_read_timeout(2);
    const auto result = coordinator.Post("/v1/announce", {{"X-Trino-Internal-Bearer", token()}},
                                         uri(worker_port), "text/plain");
    return result && result->status >= 200 && result->status < 300;
}

// 构造当前 Worker 的通告 URI，端口来自实际监听结果或固定配置。
std::string TrinoNode::uri(int port) const
{
    return endpoint(worker_host_, port);
}

// 按 TLS 配置构造 http 或 https endpoint。
std::string TrinoNode::endpoint(const std::string& host, int port) const
{
    return std::string(uses_tls() ? "https://" : "http://") + host + ":" + std::to_string(port);
}

// 判断远端 Exchange endpoint 是否在白名单；未配置白名单时只允许回环生产者。
// 空白名单是单机回环默认合同，不代表允许任意 IPv4；非回环部署必须显式配置 peers。
bool TrinoNode::allows_exchange(const std::string& host, int port) const
{
    if (exchange_peers_.empty()) {
        return worker_host_ == "127.0.0.1" && host == "127.0.0.1";
    }
    return exchange_peers_.count(host + ":" + std::to_string(port)) != 0;
}

// 生成 /v1/info 所需的最小 Trino NodeInfo JSON；节点版本固定兼容 484。
std::string TrinoNode::info(bool shutting_down) const
{
    return "{\"nodeId\":\"" + node_id_ + "\",\"state\":\"" + (shutting_down ? "SHUTTING_DOWN" : "ACTIVE") +
           "\",\"nodeVersion\":{\"version\":\"484\"},"
           "\"environment\":\"" + environment_ + "\",\"coordinator\":false,\"starting\":false,\"uptime\":\"0s\"}";
}

}
