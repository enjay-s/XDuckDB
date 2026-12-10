#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

struct _duckdb_config;

namespace xduckdb::engine {

// 记录实例分配器独占的字节，含尚未完成的增长预留。
// 计数是进程内有界预算，不替代 DuckDB Buffer Manager、RSS 或 cgroup 内存统计。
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
    // 原子预留指定字节。额度不足时返回 false 且不修改计数，分配回调据此让 DuckDB 走 OOM 路径。
    bool reserve(std::uint64_t bytes);
    // 归还实际释放或缩容差额对应的字节；只结算预算计数，不负责释放 DuckDB 指针。
    void release(std::uint64_t bytes);

    const std::uint64_t limit_;
    std::atomic<std::uint64_t> reserved_{0};
};

}
