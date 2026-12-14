#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace xduckdb::task {

// 资源超限异常。kind 标识资源 owner（Worker Exchange、DuckDB 内存/spill 或上游 Exchange/spill），
// message 只保存脱敏原因，供 TaskStatus、Trino 错误码和指标分类映射，不记录凭据或完整查询数据。
class ResourceLimitExceeded : public std::runtime_error {
public:
    // kind 用于把异常映射到 Worker 的可观测错误码和运维分类。
    enum class Kind { worker_memory, duckdb_memory, duckdb_spill, upstream_memory, upstream_spill };
    using std::runtime_error::runtime_error;
    // kind 标明资源 owner，message 由调用方脱敏；异常只用于状态映射，不记录凭据或完整查询数据。
    ResourceLimitExceeded(std::string message, Kind kind)
        : std::runtime_error(message), kind_(kind) {}

    // 返回本次超限对应的资源 owner，而不是通用 runtime_error 分类。
    Kind kind() const { return kind_; }

private:
    Kind kind_ = Kind::worker_memory;
};

// 保存每个 DuckDB Connection 独立使用的算子中间状态额度。
// 多个 Connection 不会共享或累计这个额度；0 表示不设置 Connection-local 限制，
// 继续使用 DuckDB 实例全局 memory_limit。
struct QueryMemoryLimit {
    std::uint64_t operator_bytes = 0;
};

}
