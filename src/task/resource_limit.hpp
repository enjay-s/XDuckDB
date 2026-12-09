#pragma once

#include <stdexcept>
#include <string>

namespace xduckdb::task {

class ResourceLimitExceeded : public std::runtime_error {
public:
    // kind 用于把异常映射到 Worker 的可观测错误码和运维分类。
    enum class Kind { worker_memory, duckdb_memory, duckdb_spill, upstream_memory, upstream_spill };
    using std::runtime_error::runtime_error;
    ResourceLimitExceeded(std::string message, Kind kind)
        : std::runtime_error(message), kind_(kind) {}

    // 返回本次超限对应的资源 owner，而不是通用 runtime_error 分类。
    Kind kind() const { return kind_; }

private:
    Kind kind_ = Kind::worker_memory;
};

}
