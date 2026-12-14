#include "engine/duckdb_memory.hpp"
#include "engine/query_memory.hpp"
#include "duckdb.hpp"
#include "duckdb/common/allocator.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/main/config.hpp"
#include "duckdb/storage/buffer_manager.hpp"

#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>

namespace {

constexpr duckdb::idx_t mib = 1024 * 1024;
constexpr duckdb::idx_t hard_limit = 4 * mib;

struct CappedAllocator : duckdb::PrivateAllocatorData {
    duckdb::idx_t used = 0;

    static duckdb::data_ptr_t allocate(duckdb::PrivateAllocatorData* data, duckdb::idx_t bytes)
    {
        auto& allocator = data->Cast<CappedAllocator>();
        if (bytes > hard_limit - allocator.used) return nullptr;
        auto pointer = duckdb::Allocator::DefaultAllocate(nullptr, bytes);
        if (pointer) allocator.used += bytes;
        return pointer;
    }

    static void release(duckdb::PrivateAllocatorData* data, duckdb::data_ptr_t pointer, duckdb::idx_t bytes)
    {
        duckdb::Allocator::DefaultFree(nullptr, pointer, bytes);
        data->Cast<CappedAllocator>().used -= bytes;
    }

    static duckdb::data_ptr_t resize(duckdb::PrivateAllocatorData* data, duckdb::data_ptr_t pointer,
                                    duckdb::idx_t old_bytes, duckdb::idx_t new_bytes)
    {
        auto& allocator = data->Cast<CappedAllocator>();
        const auto other = allocator.used - old_bytes;
        if (new_bytes > hard_limit - other) return nullptr;
        auto next = duckdb::Allocator::DefaultReallocate(nullptr, pointer, old_bytes, new_bytes);
        if (next) allocator.used = other + new_bytes;
        return next;
    }
};

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template <typename Allocate>
void expect_rejected(Allocate allocate, const char* message)
{
    try {
        allocate();
    } catch (const duckdb::OutOfMemoryException&) {
        return;
    }
    throw std::runtime_error(message);
}

void configure(duckdb::DBConfig& config, const char* memory_limit)
{
    config.SetOptionByName("threads", duckdb::Value("1"));
    config.SetOptionByName("async_threads", duckdb::Value("1"));
    config.SetOptionByName("memory_limit", duckdb::Value(memory_limit));
}

void test_pool_growth()
{
    duckdb::DBConfig config;
    configure(config, "4MiB");
    duckdb::DuckDB database(nullptr, &config);
    auto& pool = duckdb::BufferManager::GetBufferManager(*database.instance);
    auto& allocator = pool.GetBufferAllocator();
    auto pointer = allocator.AllocateData(mib);
    bool rejected = false;
    try {
        pointer = allocator.ReallocateData(pointer, mib, 5 * mib);
    } catch (const duckdb::OutOfMemoryException&) {
        rejected = true;
    }
    const auto retained = pool.GetUsedMemory();
    allocator.FreeData(pointer, rejected ? mib : 5 * mib);
    require(rejected, "DuckDB pool allowed a 4 MiB growth on top of a live 1 MiB allocation");
    require(retained == mib, "rejected growth changed the pool balance");
    require(pool.GetUsedMemory() == 0, "pool retained bytes after freeing the original block");
}

void configure_cap(duckdb::DBConfig& config, CappedAllocator*& counter)
{
    configure(config, "32MiB");
    auto cap = duckdb::make_uniq<CappedAllocator>();
    counter = cap.get();
    config.allocator = duckdb::make_uniq<duckdb::Allocator>(CappedAllocator::allocate, CappedAllocator::release,
                                                          CappedAllocator::resize, std::move(cap));
}

void test_allocation_failure()
{
    duckdb::DBConfig config;
    CappedAllocator* counter;
    configure_cap(config, counter);
    duckdb::DuckDB database(nullptr, &config);
    auto& pool = duckdb::BufferManager::GetBufferManager(*database.instance);
    auto& allocator = pool.GetBufferAllocator();
    expect_rejected([&] { allocator.Allocate(5 * mib); }, "underlying allocator accepted 5 MiB");
    require(pool.GetUsedMemory() == 0 && counter->used == 0, "failed allocation leaked pool accounting");
}

void test_resize_failure()
{
    duckdb::DBConfig config;
    CappedAllocator* counter;
    configure_cap(config, counter);
    duckdb::DuckDB database(nullptr, &config);
    auto& pool = duckdb::BufferManager::GetBufferManager(*database.instance);
    auto& allocator = pool.GetBufferAllocator();
    auto pointer = allocator.AllocateData(hard_limit);
    pointer[0] = 47;
    try {
        expect_rejected([&] { pointer = allocator.ReallocateData(pointer, hard_limit, hard_limit + 4096); },
                        "underlying allocator accepted an over-budget 4 KiB growth");
        require(pool.GetUsedMemory() == hard_limit && counter->used == hard_limit,
                "rejected 4 KiB growth changed the logical or allocated balance");
        require(pointer[0] == 47, "failed growth changed the original allocation");
        pointer = allocator.ReallocateData(pointer, hard_limit, mib);
    } catch (...) {
        allocator.FreeData(pointer, counter->used);
        throw;
    }
    const auto retained = pool.GetUsedMemory();
    const auto used = counter->used;
    const auto preserved = pointer[0];
    allocator.FreeData(pointer, mib);
    require(retained == mib && used == mib, "successful shrink did not return the difference");
    require(preserved == 47, "successful shrink changed retained contents");
    require(pool.GetUsedMemory() == 0 && counter->used == 0, "free did not return the complete balance");
}

void test_worker_budget()
{
    auto budget = std::make_shared<xduckdb::engine::DuckDBMemoryBudget>(hard_limit);
    {
        duckdb::DBConfig config;
        configure(config, "32MiB");
        xduckdb::engine::DuckDBMemoryBudget::install(reinterpret_cast<duckdb_config>(&config), budget);
        duckdb::DuckDB database(nullptr, &config);
        auto& pool = duckdb::BufferManager::GetBufferManager(*database.instance);
        auto& allocator = pool.GetBufferAllocator();
        const auto initial = budget->reserved();
        require(initial < hard_limit, "initial allocation filled the Worker budget");
        const auto remaining = hard_limit - initial;
        auto pointer = allocator.AllocateData(remaining);
        pointer[0] = 47;
        try {
            require(budget->reserved() == hard_limit, "Worker did not charge the allocated bytes");
            expect_rejected([&] { allocator.Allocate(4096); }, "Worker allowed an allocation above its hard limit");
            expect_rejected([&] { allocator.ReallocateData(pointer, remaining, remaining + 4096); },
                            "Worker allowed a 4 KiB growth above its hard limit");
            require(budget->reserved() == hard_limit && pool.GetUsedMemory() == remaining && pointer[0] == 47,
                    "a rejected allocation changed a live reservation or buffer");
        } catch (...) {
            allocator.FreeData(pointer, remaining);
            throw;
        }
        pointer = allocator.ReallocateData(pointer, remaining, remaining / 2);
        require(budget->reserved() == initial + remaining / 2, "Worker did not release the shrink difference");
        allocator.FreeData(pointer, remaining / 2);
        require(budget->reserved() == initial && pool.GetUsedMemory() == 0, "Worker did not return the buffer");
    }
    require(budget->reserved() == 0, "DuckDB teardown left an allocation reserved");
}

void test_connection_operator_limit()
{
    duckdb::DBConfig config;
    configure(config, "64MiB");
    duckdb::DuckDB database(nullptr, &config);
    duckdb::Connection limited(database);
    duckdb::Connection control(database);

    xduckdb::engine::apply_connection_operator_memory_limit(
        reinterpret_cast<duckdb_connection>(&limited), 0);
    xduckdb::engine::apply_connection_operator_memory_limit(
        reinterpret_cast<duckdb_connection>(&limited), 2 * mib);
    auto setting = limited.Query("SELECT current_setting('operator_memory_limit')");
    require(!setting->HasError(), "Could not read the Connection-local operator limit");
    require(setting->Collection().GetValue(0, 0).ToString() == "2.0 MiB", "Operator limit was not applied as bytes");

    auto control_setting = control.Query("SELECT current_setting('operator_memory_limit')");
    require(!control_setting->HasError() && control_setting->Collection().GetValue(0, 0).IsNull(),
            "A sibling Connection inherited the Query-local operator limit");

    auto overflow = limited.Query("SELECT COUNT(*) FROM (SELECT i FROM range(10000000) t(i) ORDER BY random())");
    require(overflow->HasError() &&
                overflow->GetErrorType() == duckdb::ExceptionType::OUT_OF_MEMORY,
            "Connection operator limit did not reject an oversized sort");

    auto recovery = limited.Query("SELECT 42");
    require(!recovery->HasError() && recovery->Collection().GetValue(0, 0).GetValue<int64_t>() == 42,
            "A failed operator limit left the Connection unable to run a control query");

    auto control_query = control.Query("SELECT COUNT(*) FROM range(1000)");
    require(!control_query->HasError(), "The limited Connection affected a sibling Connection");
}

void test_connection_operator_limits_are_independent()
{
    duckdb::DBConfig config;
    configure(config, "64MiB");
    duckdb::DuckDB database(nullptr, &config);
    duckdb::Connection first(database);
    duckdb::Connection second(database);

    constexpr duckdb::idx_t limit = 4 * mib;
    xduckdb::engine::apply_connection_operator_memory_limit(
        reinterpret_cast<duckdb_connection>(&first), limit);
    xduckdb::engine::apply_connection_operator_memory_limit(
        reinterpret_cast<duckdb_connection>(&second), limit);

    // 两个 Connection 各有独立的 4 MiB 算子预算。若实现错误地把额度当成
    // Database 级共享总额，两个连接的排序会互相挤占并可能提前 OOM。
    auto first_sort = first.Query(
        "SELECT COUNT(*) FROM (SELECT i FROM range(400000) t(i) ORDER BY random())");
    require(!first_sort->HasError(), "The first independent operator budget rejected a valid sort");
    auto second_sort = second.Query(
        "SELECT COUNT(*) FROM (SELECT i FROM range(400000) t(i) ORDER BY random())");
    require(!second_sort->HasError(), "A sibling Connection shared or exhausted the operator budget");
}

class Buffer {
public:
    explicit Buffer(duckdb::Allocator& allocator)
        : allocator_(allocator), data_(allocator.AllocateData(mib))
    {
        data_[0] = 47;
    }

    ~Buffer() { allocator_.FreeData(data_, size_); }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    void resize(duckdb::idx_t size)
    {
        data_ = allocator_.ReallocateData(data_, size_, size);
        size_ = size;
    }

    bool grow()
    {
        try {
            resize(4 * mib);
            return true;
        } catch (const duckdb::OutOfMemoryException&) {
            return false;
        }
    }

    bool contents_preserved() const { return data_[0] == 47; }

private:
    duckdb::Allocator& allocator_;
    duckdb::data_ptr_t data_;
    duckdb::idx_t size_ = mib;
};

void test_concurrent_pool_growth()
{
    duckdb::DBConfig config;
    configure(config, "6MiB");
    duckdb::DuckDB database(nullptr, &config);
    auto& pool = duckdb::BufferManager::GetBufferManager(*database.instance);
    auto& allocator = pool.GetBufferAllocator();
    for (unsigned round = 0; round < 24; ++round) {
        {
            Buffer first(allocator);
            Buffer second(allocator);
            std::mutex start;
            std::future<bool> first_result, second_result;
            const auto try_growth = [&](Buffer& buffer) {
                {
                    const std::lock_guard<std::mutex> wait(start);
                }
                return buffer.grow();
            };
            {
                const std::lock_guard<std::mutex> wait(start);
                first_result = std::async(std::launch::async, try_growth, std::ref(first));
                second_result = std::async(std::launch::async, try_growth, std::ref(second));
            }
            bool first_grew = first_result.get();
            const bool second_grew = second_result.get();
            // 两边都看到临时预留时可能同时被拒绝。等回滚结束后允许一边重试。
            if (!first_grew && !second_grew) first_grew = first.grow();
            require(first_grew != second_grew, "exactly one of two concurrent growths must fit");
            require(pool.GetUsedMemory() == 5 * mib, "concurrent growth charged incorrect bytes");
            (first_grew ? first : second).resize(mib);
            require(pool.GetUsedMemory() == 2 * mib && first.contents_preserved() && second.contents_preserved(),
                    "concurrent resize changed retained bytes or buffer contents");
        }
        require(pool.GetUsedMemory() == 0, "concurrent resize leaked pool accounting");
    }
}

}

int main()
{
    int failures = 0;
    for (const auto test : {test_pool_growth, test_allocation_failure, test_resize_failure,
                            test_worker_budget, test_connection_operator_limit,
                            test_connection_operator_limits_are_independent, test_concurrent_pool_growth}) {
        try {
            test();
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << error.what() << '\n';
        }
    }
    return failures != 0;
}
