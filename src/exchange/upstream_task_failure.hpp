#pragma once

#include <stdexcept>
#include <string>

namespace xduckdb::exchange {

// 上游 Task 已返回稳定的 Trino TaskFailure 分类。
// 下游 RemoteSource 必须保留原始错误码，避免用普通传输异常覆盖首个根因。
class UpstreamTaskFailure : public std::runtime_error {
public:
    UpstreamTaskFailure(std::string error_name, std::string message)
        : std::runtime_error(std::move(message)), error_name_(std::move(error_name)) {}

    const std::string& error_name() const noexcept { return error_name_; }

private:
    std::string error_name_;
};

}  // namespace xduckdb::exchange
