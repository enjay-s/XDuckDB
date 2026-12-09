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

    // 返回安装到 DuckDB 自定义分配器中的物理分配预算上限。
    std::uint64_t limit() const { return limit_; }
    // 返回当前已预留字节；释放路径和分配路径都通过同一原子计数结算。
    std::uint64_t reserved() const { return reserved_.load(std::memory_order_relaxed); }

    // 把预算对象安装到固定版本 DuckDB C API config 的分配器回调。
    // budget 由调用方的 main/实例生命周期持有，配置打开数据库前完成安装。
    static void install(_duckdb_config* config, std::shared_ptr<DuckDBMemoryBudget> budget);

private:
    struct AllocatorData;
    bool reserve(std::uint64_t bytes);
    void release(std::uint64_t bytes);

    const std::uint64_t limit_;
    std::atomic<std::uint64_t> reserved_{0};
};

}
