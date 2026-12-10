#pragma once

#include <stdexcept>
#include <string>

namespace xduckdb::plan {

// 表示 Fragment 已被识别，但当前 DuckDB Worker 不具备对应语义。
// 与 JSON/请求合同错误区分：前者需要登记为 Trino Task 失败并返回 REMOTE_TASK_ERROR，
// 后者仍按同步 HTTP 400 拒绝，避免把非法请求伪装成执行失败。
class UnsupportedFragment : public std::invalid_argument {
public:
    // message 只描述可公开的计划能力边界，不携带请求体、凭据或内部连接信息。
    explicit UnsupportedFragment(std::string message)
        : std::invalid_argument(std::move(message)) {}
};

}
