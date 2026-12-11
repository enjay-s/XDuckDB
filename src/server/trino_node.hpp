#pragma once

#include <array>
#include <string>
#include <string_view>
#include <unordered_set>

namespace xduckdb::server {

// Worker 与 Coordinator/其他 Worker 通信所需的 TLS 身份。
// certificate/private_key 用于入站服务端，ca 用于校验 Coordinator 和 Exchange 生产者。
struct TlsConfig {
    std::string certificate;
    std::string private_key;
    std::string ca;
};

// 保存 Trino 484 节点身份、内部 JWT 密钥和 Direct Exchange 白名单。
// 该对象在进程启动后不可变，可被 HTTP 线程和 Exchange 线程并发读取。
class TrinoNode {
public:
    // 构造期校验端口、节点名、环境名、共享密钥、IPv4 地址、TLS 三件套和 peer 白名单。
    // shared_secret 与 exchange_peers 只在调用期间使用，构造后复制字符串并派生固定 HMAC 密钥；
    // TlsConfig 按值取得所有权。任意配置非法都抛 std::invalid_argument，且不发起网络请求。
    // 成功构造后对象不可变，发布给其他线程后可并发调用 const 方法。
    TrinoNode(int coordinator_port, std::string node_id, std::string environment,
              std::string_view shared_secret, std::string coordinator_host = "127.0.0.1",
              std::string worker_host = "127.0.0.1", std::string_view exchange_peers = {}, TlsConfig tls = {});

    // 向 Coordinator 的 /v1/announce 注册本 Worker，收到 2xx 才视为成功。
    bool announce(int worker_port) const;
    // 校验入站内部 JWT 的 HS256 签名、过期时间和非空 sub。
    bool authenticate(std::string_view token) const;
    // 生成 Trino NodeInfo JSON；停机状态不影响已经登记的 Task。
    std::string info(bool shutting_down) const;
    const std::string& id() const { return node_id_; }
    // 生成短期内部 JWT，用于注册和访问其他 Worker 的结果接口。
    std::string token() const;
    const std::string& host() const { return worker_host_; }
    const TlsConfig& tls() const { return tls_; }
    // CA 非空即表示启用 TLS；构造函数同时要求证书和私钥非空，因此合法配置一定三项齐备。
    bool uses_tls() const { return !tls_.ca.empty(); }
    // 返回 Worker 对外通告的完整 endpoint。
    std::string uri(int port) const;
    // 按当前 TLS 配置拼接指定主机和端口的 endpoint。
    std::string endpoint(const std::string& host, int port) const;
    // 判断 RemoteSplit 的 host:port 是否允许访问；未配置白名单时只允许回环。
    bool allows_exchange(const std::string& host, int port) const;

private:
    int coordinator_port_;
    std::string node_id_;
    std::string environment_;
    std::string coordinator_host_;
    std::string worker_host_;
    std::unordered_set<std::string> exchange_peers_;
    TlsConfig tls_;
    std::array<unsigned char, 32> key_;
};

}
