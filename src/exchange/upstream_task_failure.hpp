#pragma once

#include <stdexcept>
#include <string>

namespace xduckdb::exchange {

// 上游 Task 已返回稳定的 Trino TaskFailure 分类。构造前必须核验 task ID、实例和终态状态，
// 并保留原始 error name；message 只保存脱敏诊断，供下游映射错误码而不复制完整上游报文。
// 下游 RemoteSource 必须保留原始错误码，避免用普通传输异常覆盖首个根因。
//
// 该异常只保存经过 task ID、实例和终态状态核验的错误名与脱敏消息。
// 网络 408/503、响应头不匹配或实例切换不能直接构造本异常；这些情况先按
// 可重试传输失败或本地协议错误处理。ScanTask 捕获后写入
// XDuckDBUpstreamTaskFailure，并继续映射为 REMOTE_TASK_ERROR / 65542。
class UpstreamTaskFailure : public std::runtime_error {
public:
    // 保存已经过 Task 身份和终态核验的错误名与脱敏消息，供下游映射原始错误码。
    UpstreamTaskFailure(std::string error_name, std::string message)
        : std::runtime_error(std::move(message)), error_name_(std::move(error_name)) {}

    const std::string& error_name() const noexcept { return error_name_; }

private:
    std::string error_name_;
};

}  // namespace xduckdb::exchange
