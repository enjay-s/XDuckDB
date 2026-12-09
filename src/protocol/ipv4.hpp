#pragma once

#include <arpa/inet.h>

#include <string>

namespace xduckdb::protocol {

// 校验 RemoteSplit host 是数字 IPv4 且不是 0.0.0.0 或组播/保留地址。
// 该函数只验证语法和地址类别，不解析主机名，也不建立网络连接。
// 实际访问仍由 TrinoNode::allows_exchange 做白名单授权，两个检查不能互相替代。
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
