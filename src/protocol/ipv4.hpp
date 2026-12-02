#pragma once

#include <arpa/inet.h>

#include <string>

namespace xduckdb::protocol {

inline bool valid_ipv4(const std::string& host)
{
    in_addr address{};
    if (host.find('\0') != std::string::npos || inet_pton(AF_INET, host.c_str(), &address) != 1) {
        return false;
    }
    const auto bits = ntohl(address.s_addr);
    return bits != 0 && (bits >> 24) < 224;
}

}
