#pragma once

#include <array>
#include <string>
#include <string_view>
#include <unordered_set>

namespace xduckdb::server {

struct TlsConfig {
    std::string certificate;
    std::string private_key;
    std::string ca;
};

class TrinoNode {
public:
    TrinoNode(int coordinator_port, std::string node_id, std::string environment,
              std::string_view shared_secret, std::string coordinator_host = "127.0.0.1",
              std::string worker_host = "127.0.0.1", std::string_view exchange_peers = {}, TlsConfig tls = {});

    bool announce(int worker_port) const;
    bool authenticate(std::string_view token) const;
    std::string info(bool shutting_down) const;
    const std::string& id() const { return node_id_; }
    std::string token() const;
    const std::string& host() const { return worker_host_; }
    const TlsConfig& tls() const { return tls_; }
    bool uses_tls() const { return !tls_.ca.empty(); }
    std::string uri(int port) const;
    std::string endpoint(const std::string& host, int port) const;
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
