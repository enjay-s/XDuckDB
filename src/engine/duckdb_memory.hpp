#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

struct _duckdb_config;

namespace xduckdb::engine {

// 记录实例分配器独占的字节，含尚未完成的增长预留。
class DuckDBMemoryBudget {
public:
    explicit DuckDBMemoryBudget(std::uint64_t limit) : limit_(limit) {}

    std::uint64_t limit() const { return limit_; }
    std::uint64_t reserved() const { return reserved_.load(std::memory_order_relaxed); }

    static void install(_duckdb_config* config, std::shared_ptr<DuckDBMemoryBudget> budget);

private:
    struct AllocatorData;
    bool reserve(std::uint64_t bytes);
    void release(std::uint64_t bytes);

    const std::uint64_t limit_;
    std::atomic<std::uint64_t> reserved_{0};
};

}
