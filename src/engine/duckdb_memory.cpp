// DuckDB 自定义分配器与进程级物理分配额度。
// 分配器先记账再调用默认分配器；DuckDB 依赖空指针表达 OOM，因此拒绝分配时不得抛异常。

#include "engine/duckdb_memory.hpp"

#include "duckdb/common/allocator.hpp"
#include "duckdb/main/config.hpp"

#include <new>
#include <utility>

namespace xduckdb::engine {

struct DuckDBMemoryBudget::AllocatorData : duckdb::PrivateAllocatorData {
    // AllocatorData 的生命周期由 DuckDB Allocator 持有，并通过 shared_ptr 共享预算。
    explicit AllocatorData(std::shared_ptr<DuckDBMemoryBudget> memory) : budget(std::move(memory)) {}

    // 预留失败返回 nullptr，让 DuckDB 将其转换为标准 OUT_OF_MEMORY 错误。
    static duckdb::data_ptr_t allocate(duckdb::PrivateAllocatorData* data, duckdb::idx_t bytes)
    {
        auto& budget = *data->Cast<AllocatorData>().budget;
        if (!budget.reserve(bytes)) return nullptr;
        duckdb::data_ptr_t pointer = nullptr;
        try {
            pointer = duckdb::Allocator::DefaultAllocate(nullptr, bytes);
        } catch (const std::bad_alloc&) {
            // DuckDB 将空指针转换为 OUT_OF_MEMORY。
        }
        if (!pointer) budget.release(bytes);
        return pointer;
    }

    // 默认释放成功后才减少记账；bytes 是分配器合同给出的原始块大小。
    static void free(duckdb::PrivateAllocatorData* data, duckdb::data_ptr_t pointer, duckdb::idx_t bytes)
    {
        duckdb::Allocator::DefaultFree(nullptr, pointer, bytes);
        data->Cast<AllocatorData>().budget->release(bytes);
    }

    // 扩容只预留增量，缩容释放差额；任何失败都保持原指针和预算一致。
    static duckdb::data_ptr_t resize(duckdb::PrivateAllocatorData* data, duckdb::data_ptr_t pointer,
                                     duckdb::idx_t old_bytes, duckdb::idx_t new_bytes)
    {
        // realloc(ptr, 0) 可以释放原块，违反 DuckDB 的失败保留合同。
        if (new_bytes == 0) return nullptr;
        auto& budget = *data->Cast<AllocatorData>().budget;
        const auto growth = new_bytes > old_bytes ? new_bytes - old_bytes : 0;
        if (!budget.reserve(growth)) return nullptr;
        auto resized = duckdb::Allocator::DefaultReallocate(nullptr, pointer, old_bytes, new_bytes);
        if (!resized) {
            budget.release(growth);
        } else if (new_bytes < old_bytes) {
            budget.release(old_bytes - new_bytes);
        }
        return resized;
    }

    std::shared_ptr<DuckDBMemoryBudget> budget;
};

// 在打开 DuckDB 实例前替换固定版本 C API 配置中的分配器。
void DuckDBMemoryBudget::install(_duckdb_config* config, std::shared_ptr<DuckDBMemoryBudget> budget)
{
    // 固定版本的 C API 配置句柄持有 DBConfig，打开实例时转交分配器。
    reinterpret_cast<duckdb::DBConfig*>(config)->allocator = duckdb::make_uniq<duckdb::Allocator>(
        AllocatorData::allocate, AllocatorData::free, AllocatorData::resize,
        duckdb::make_uniq<AllocatorData>(std::move(budget)));
}

// CAS 预留 bytes；额度不足时立即失败，避免长时间持有分配锁。
bool DuckDBMemoryBudget::reserve(std::uint64_t bytes)
{
    auto current = reserved();
    while (bytes <= limit_ - current) {
        if (reserved_.compare_exchange_weak(current, current + bytes, std::memory_order_relaxed)) return true;
    }
    return false;
}

// 归还已释放或缩容产生的字节，使用 relaxed 原子操作匹配分配器热路径。
void DuckDBMemoryBudget::release(std::uint64_t bytes)
{
    reserved_.fetch_sub(bytes, std::memory_order_relaxed);
}

}
