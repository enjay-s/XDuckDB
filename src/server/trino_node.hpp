#pragma once

#include <array>
#include <string>
#include <string_view>

namespace xduckdb::server {

class TrinoNode {
public:
    TrinoNode(int coordinator_port, std::string node_id, std::string environment,
              std::string_view shared_secret);

    bool announce(int worker_port) const;
    bool authenticate(std::string_view token) const;
    std::string info() const;
    const std::string& id() const { return node_id_; }

private:
    std::string token() const;

    int coordinator_port_;
    std::string node_id_;
    std::string environment_;
    std::array<unsigned char, 32> key_;
};

}
