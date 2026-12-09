#include "engine/duckdb_memory.hpp"

#include "duckdb/common/allocator.hpp"
#include "duckdb/main/config.hpp"

#include <new>
#include <utility>

namespace xduckdb::engine {

struct DuckDBMemoryBudget::AllocatorData : duckdb::PrivateAllocatorData {
    explicit AllocatorData(std::shared_ptr<DuckDBMemoryBudget> memory) : budget(std::move(memory)) {}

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

    static void free(duckdb::PrivateAllocatorData* data, duckdb::data_ptr_t pointer, duckdb::idx_t bytes)
    {
        duckdb::Allocator::DefaultFree(nullptr, pointer, bytes);
        data->Cast<AllocatorData>().budget->release(bytes);
    }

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

void DuckDBMemoryBudget::install(_duckdb_config* config, std::shared_ptr<DuckDBMemoryBudget> budget)
{
    // 固定版本的 C API 配置句柄持有 DBConfig，打开实例时转交分配器。
    reinterpret_cast<duckdb::DBConfig*>(config)->allocator = duckdb::make_uniq<duckdb::Allocator>(
        AllocatorData::allocate, AllocatorData::free, AllocatorData::resize,
        duckdb::make_uniq<AllocatorData>(std::move(budget)));
}

bool DuckDBMemoryBudget::reserve(std::uint64_t bytes)
{
    auto current = reserved();
    while (bytes <= limit_ - current) {
        if (reserved_.compare_exchange_weak(current, current + bytes, std::memory_order_relaxed)) return true;
    }
    return false;
}

void DuckDBMemoryBudget::release(std::uint64_t bytes)
{
    reserved_.fetch_sub(bytes, std::memory_order_relaxed);
}

}
