#include "engine/remote_page_stream.hpp"

#include "duckdb/catalog/catalog.hpp"
#include "duckdb/function/table_function.hpp"
#include "duckdb/main/capi/capi_internal.hpp"
#include "duckdb/main/client_context_state.hpp"
#include "duckdb/parallel/interrupt.hpp"
#include "duckdb/parser/parsed_data/create_table_function_info.hpp"
#include "protocol/result_http.hpp"

#include <algorithm>
#include <mutex>

namespace xduckdb::engine {
namespace {

using Clock = std::chrono::steady_clock;

// 计算单次内部阶段耗时；计时值只进入 Task timing，不参与资源计费。
std::chrono::nanoseconds elapsed(Clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
}

// 将 Trino 物理 Block 映射为 DuckDB 逻辑类型。未知枚举必须 fail closed，
// 不能把新 Block 静默解释成 BIGINT 或 BLOB。
duckdb::LogicalType source_type(protocol::BlockType type)
{
    using Type = duckdb::LogicalType;
    switch (type) {
        case protocol::BlockType::long_array: return Type::BIGINT;
        case protocol::BlockType::variable_width: return Type::BLOB;
        case protocol::BlockType::int_array: return Type::INTEGER;
        case protocol::BlockType::int128_array: return Type::HUGEINT;
        case protocol::BlockType::bit_array: return Type::BOOLEAN;
    }
    throw std::logic_error("Unknown RemoteSource Block type");
}

// C API 连接句柄实际持有 DuckDB C++ Connection；调用方保证连接在当前 Task 中串行使用。
duckdb::ClientContext& context(duckdb_connection connection)
{
    return *reinterpret_cast<duckdb::Connection*>(connection)->context;
}

// 每路 RemoteSource 使用独立注册键，防止同一连接上的多个输入通道互相覆盖等待状态。
std::string binding_key(std::int64_t channel)
{
    return std::string(RemotePageStream::function_name) + '/' + std::to_string(channel);
}

}

// 只保存可直接生成有界 IN 谓词的小集合，多路物化广播和流式广播使用同一上限。
void BroadcastKeys::append(const protocol::BigintColumn& column)
{
    constexpr std::size_t limit = 256;
    if (!values_) return;
    if (column.size() > limit - values_->size()) {
        values_.reset();
        return;
    }
    for (const auto& key : column) {
        if (key) values_->push_back(*key);
    }
}

std::size_t BroadcastMask::index(std::int64_t key)
{
    // 取乘法散列的高位，避免递增键或低位固定的键集中在少量槽位。
    return (static_cast<std::uint64_t>(key) * 11400714819323198485ULL) >> (64 - bits);
}

bool BroadcastMask::append(const protocol::BigintColumn& column)
{
    if (column.size() > remaining_) return false;
    remaining_ -= column.size();
    for (const auto& key : column) {
        if (key) entries_.set(index(*key));
    }
    return true;
}

void BroadcastMask::filter(iceberg::ProjectedRows& rows, std::size_t channel) const
{
    const auto& keys = std::get<protocol::BigintColumn>(rows.columns.at(channel));
    if (keys.size() != rows.count) throw std::invalid_argument("Broadcast probe key size mismatch");
    std::vector<std::size_t> selected;
    selected.reserve(rows.count);
    for (std::size_t i = 0; i < rows.count; ++i) {
        if (keys[i] && entries_[index(*keys[i])]) selected.push_back(i);
    }
    if (selected.size() == rows.count) return;
    for (auto& column : rows.columns) {
        std::visit([&](auto& values) {
            if (values.size() != rows.count) throw std::invalid_argument("Broadcast probe column size mismatch");
            for (std::size_t i = 0; i < selected.size(); ++i) values[i] = values[selected[i]];
            values.resize(selected.size());
        }, column);
    }
    rows.count = selected.size();
}

struct RemotePageStream::State {
    State(std::vector<protocol::BlockType> types, std::optional<std::size_t> key)
        : layout(std::move(types)), broadcast_key(key)
    {
        if (key) {
            if (layout.at(*key) != protocol::BlockType::long_array) {
                throw std::invalid_argument("Expected a BIGINT broadcast key");
            }
            keys.emplace();
            mask = std::make_shared<BroadcastMask>();
        }
    }

    // 每个读取者独占一页。超过一个向量的页交还剩余游标，不复制列或底层字符串。
    struct Batch {
        protocol::ProjectionPage columns;
        std::size_t rows = 0;
        std::size_t position = 0;
    };

    // 只看新解码的整页，续读 chunk 不重复收集。精确集合和位图分别超限后永久放弃。
    void collect_keys(const Batch& batch)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        if (!keys) return;
        const auto& column = std::get<protocol::BigintColumn>(batch.columns.at(*broadcast_key));
        keys->append(column);
        if (mask && !mask->append(column)) mask.reset();
    }

    // finish 可能先于最后一个读取者返回。精确集合和位图必须遵循同一封口条件。
    bool broadcast_complete() const
    {
        return keys && complete && readers == 0 && pending.empty() && page_index == pages.size();
    }

    // 锁内区分等待下一份输入和等待其他读取者释放解码额度。
    bool needs_input() const
    {
        return !complete && !waiters.empty() && readers == 0 && pending.empty() && page_index == pages.size();
    }

    // 只唤醒有页可领的任务。调用方在解锁后执行回调。
    void take_waiters(std::vector<duckdb::InterruptState>& ready, std::size_t count)
    {
        if (count >= waiters.size()) {
            ready.swap(waiters);
            return;
        }
        while (count-- > 0) {
            ready.push_back(std::move(waiters.back()));
            waiters.pop_back();
        }
    }

    // 当前页的解码和向量写入均不占用游标锁，保留单向量的展开字节上限。
    static std::size_t copy_chunk(Batch& batch, duckdb::DataChunk& output)
    {
        // 字典或 RLE 的多个位置可能引用同一字符串，复制到 DuckDB 前限制展开后大小。
        const auto& columns = batch.columns;
        const auto position = batch.position;
        auto remaining = protocol::result_buffer_bytes;
        const auto capacity = std::min<std::size_t>(output.GetCapacity(), batch.rows - position);
        // 固定宽度列的预算与 NULL 无关，按首行一次计算整批容量。
        const bool variable = std::any_of(columns.begin(), columns.end(), [](const auto& column) {
            return std::holds_alternative<protocol::VarcharColumn>(column);
        });
        std::size_t count = 0;
        if (!variable) {
            const auto width = protocol::projection_row_bytes(columns, position);
            if (width) count = std::min(capacity, remaining / width);
        } else {
            for (; count < capacity; ++count) {
                const auto bytes = protocol::projection_row_bytes(columns, position + count);
                if (bytes > remaining) break;
                remaining -= bytes;
            }
        }
        if (count == 0) {
            throw duckdb::OutOfMemoryException("Trino RemoteSource row exceeds the vector byte budget");
        }
        write_projection_chunk(reinterpret_cast<duckdb_data_chunk>(&output), columns, position, count);
        batch.position += count;
        return count;
    }

    // 在锁内领取页并预留位置数。未交付的剩余行继续占用原页的全部额度。
    void read(duckdb::TableFunctionInput& input, duckdb::DataChunk& output)
    {
        for (;;) {
            Batch batch;
            std::string_view page;
            std::function<void()> wake;
            std::vector<duckdb::InterruptState> ready;
            std::unique_lock<std::mutex> lock(mutex);
            if (!pending.empty()) {
                batch = std::move(pending.back());
                pending.pop_back();
            } else {
                const bool available = page_index < pages.size();
                const auto rows = available ? protocol::page_positions(pages[page_index]) : 0;
                if (!available || rows > protocol::max_page_positions - reserved_rows) {
                    if (!available && complete) return;
                    if (!input.interrupt_state || input.results_execution_mode != duckdb::AsyncResultsExecutionMode::TASK_EXECUTOR) {
                        throw duckdb::InternalException("RemoteSource requires asynchronous DuckDB execution");
                    }
                    waiters.push_back(*input.interrupt_state);
                    work.peak_waiters = std::max(work.peak_waiters, waiters.size());
                    input.async_result = duckdb::AsyncResultType::BLOCKED;
                    if (needs_input()) wake.swap(input_needed);
                    lock.unlock();
                    if (wake) wake();
                    return;
                }
                page = pages[page_index++];
                batch.rows = rows;
                reserved_rows += rows;
            }
            work.peak_readers = std::max(work.peak_readers, ++readers);
            lock.unlock();

            RemotePageWork delta;
            try {
                if (!page.empty()) {
                    const auto started = Clock::now();
                    batch.columns = projection ? projection->decode(page) : protocol::decode_projection(page);
                    protocol::require_projection_layout(batch.columns, layout);
                    if (broadcast_key) collect_keys(batch);
                    delta.decode = elapsed(started);
                    ++delta.pages;
                }
                if (batch.rows) {
                    const auto started = Clock::now();
                    delta.rows = copy_chunk(batch, output);
                    delta.chunk = elapsed(started);
                }
            } catch (...) {
                // 由 DuckDB 传播原始错误。禁止后续输入覆盖尚在读取的响应体。
                lock.lock();
                --readers;
                keys.reset();
                complete = true;
                throw;
            }

            // 列存储先于额度释放，避免新读者在前一页析构前重复使用同一份预算。
            if (batch.position == batch.rows) batch.columns.clear();
            lock.lock();
            work += delta;
            --readers;
            if (batch.position < batch.rows) {
                pending.push_back(std::move(batch));
            } else {
                reserved_rows -= batch.rows;
            }
            if (readers == 0 && pending.empty() && page_index == pages.size()) {
                // 最后一份借用视图已复制完毕，才可释放 HTTP body 或让本地扫描推进。
                pages.clear();
                std::string{}.swap(body);
                page_index = 0;
                if (complete) ready.swap(waiters);
                else if (needs_input()) wake.swap(input_needed);
            } else if (!waiters.empty() && (!pending.empty() || page_index < pages.size())) {
                take_waiters(ready, 1);
            }
            lock.unlock();
            for (auto& waiter : ready) waiter.Callback();
            if (wake) wake();
            if (delta.rows) return;
        }
    }

    const std::vector<protocol::BlockType> layout;
    const std::optional<std::size_t> broadcast_key;
    std::optional<BroadcastKeys> keys;
    std::shared_ptr<BroadcastMask> mask;
    std::mutex mutex;
    std::string body;
    std::vector<std::string_view> pages;
    const protocol::PageProjection* projection = nullptr;
    std::vector<Batch> pending;
    std::size_t page_index = 0;
    std::size_t readers = 0;
    std::size_t reserved_rows = 0;
    std::vector<duckdb::InterruptState> waiters;
    std::function<void()> input_needed;
    bool parallel = false;
    bool complete = false;
    RemotePageWork work;
};

namespace {

struct BoundSource : duckdb::FunctionData {
    explicit BoundSource(std::shared_ptr<RemotePageStream::State> input) : source(std::move(input)) {}

    duckdb::unique_ptr<duckdb::FunctionData> Copy() const override
    {
        return duckdb::make_uniq<BoundSource>(source);
    }

    bool Equals(const duckdb::FunctionData& other) const override
    {
        return source == other.Cast<BoundSource>().source;
    }

    std::shared_ptr<RemotePageStream::State> source;
};

struct ConnectionSource : duckdb::ClientContextState {
    explicit ConnectionSource(std::shared_ptr<RemotePageStream::State> source) : input(std::move(source)) {}
    std::shared_ptr<RemotePageStream::State> input;
};

// 无序输入由 DuckDB 按调度器线程数和下游算子决定并行度，通道另外约束在途页的展开量。
struct ParallelSource : duckdb::GlobalTableFunctionState {
    duckdb::idx_t MaxThreads() const override { return MAX_THREADS; }
};

// 有序输入和本地扫描沿用单任务约束。
duckdb::unique_ptr<duckdb::GlobalTableFunctionState> init_source(duckdb::ClientContext&,
                                                                 duckdb::TableFunctionInitInput& input)
{
    if (input.bind_data->Cast<BoundSource>().source->parallel) return duckdb::make_uniq<ParallelSource>();
    return duckdb::make_uniq<duckdb::GlobalTableFunctionState>();
}

// DuckDB bind 阶段按 channel 找回共享 State，并按已校验的 Page layout 声明输出列。
duckdb::unique_ptr<duckdb::FunctionData> bind_source(duckdb::ClientContext& client, duckdb::TableFunctionBindInput& input,
                                                   duckdb::vector<duckdb::LogicalType>& types,
                                                   duckdb::vector<duckdb::Identifier>& names)
{
    const auto binding = client.registered_state->Get<ConnectionSource>(binding_key(input.inputs.at(0).GetValue<std::int64_t>()));
    if (!binding) throw duckdb::InvalidInputException("RemoteSource has no Task input");
    const auto& layout = binding->input->layout;
    for (std::size_t i = 0; i < layout.size(); ++i) {
        names.emplace_back(column_name(i));
        types.push_back(source_type(layout[i]));
    }
    return duckdb::make_uniq<BoundSource>(binding->input);
}

// DuckDB 执行线程入口；所有阻塞、解码、分批和 layout 校验都委托给通道 State。
void read_source(duckdb::ClientContext&, duckdb::TableFunctionInput& input, duckdb::DataChunk& output)
{
    input.bind_data->Cast<BoundSource>().source->read(input, output);
}

}

// 在连接系统 Catalog 中注册 RemoteSource 表函数。函数身份固定，channel 由参数选择 State。
void RemotePageStream::register_function(duckdb_connection connection)
{
    auto& client = context(connection);
    client.RunFunctionInTransaction([&] {
        duckdb::CreateTableFunctionInfo info(
            duckdb::TableFunction(function_name, {duckdb::LogicalType::BIGINT}, read_source, bind_source, init_source));
        duckdb::Catalog::GetSystemCatalog(client).CreateTableFunction(client, info);
    });
}

// 注册通道 State。DuckDB FunctionData 与 Exchange 线程共享 shared_ptr，
// 因此即使 query pipeline 复制 FunctionData，也仍访问同一个输入队列和唤醒状态。
RemotePageStream::RemotePageStream(duckdb_connection connection, std::vector<protocol::BlockType> layout, std::size_t channel,
                                   bool parallel, std::optional<std::size_t> broadcast_key)
    : connection_(connection), key_(binding_key(channel)), state_(std::make_shared<State>(std::move(layout), broadcast_key))
{
    state_->parallel = parallel;
    auto& states = *context(connection_).registered_state;
    if (states.Get<ConnectionSource>(key_)) {
        throw std::logic_error("A DuckDB Task input channel is already bound");
    }
    states.Insert(key_, duckdb::make_shared_ptr<ConnectionSource>(state_));
}

// 先移除连接级注册，再释放 State；Task 的串行生命周期保证不会有后续 DuckDB read 使用它。
RemotePageStream::~RemotePageStream()
{
    context(connection_).registered_state->Remove(key_);
}

std::optional<std::vector<std::int64_t>> RemotePageStream::completed_broadcast_keys() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->broadcast_complete()) return std::nullopt;
    return state_->keys->values();
}

std::shared_ptr<const BroadcastMask> RemotePageStream::completed_broadcast_mask() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->broadcast_complete() || state_->keys->values()) return {};
    return state_->mask;
}

bool RemotePageStream::collecting_broadcast_keys() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return !state_->complete && state_->keys && (state_->keys->values() || state_->mask);
}

// 查询当前是否存在 DuckDB 等待点。锁只保护 waiter 句柄是否存在，不执行唤醒回调。
bool RemotePageStream::waiting() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->needs_input();
}

// 重新检查 waiter 和安装回调在同一把锁下完成，覆盖 step 返回到定时作业入队之间的通知窗口。
void RemotePageStream::wake_on_input(std::function<void()> wake)
{
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->complete) return;
        if (!state_->needs_input()) {
            state_->input_needed = std::move(wake);
            return;
        }
    }
    if (wake) wake();
}

// 返回当前 State 持有的 HTTP body 字节数。调用方用它做 Exchange 预算和诊断，
// 不把已经切出的 string_view 页切片重复计入另一份独立内存。
std::size_t RemotePageStream::retained_page_bytes() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->body.size();
}

// 复制累计计时和页数统计。计时包含帧切分、解码和 chunk 展开，但不包含 HTTP 传输等待。
RemotePageWork RemotePageStream::work() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->work;
}

// 接收一个完整 HTTP 响应体并切分 Page。调用方拥有 body 所有权；函数只在等待点存在且流未结束时接受数据。
// 锁内替换 body 和 Page 视图，锁外执行 DuckDB 唤醒回调，避免在状态锁内运行执行器代码。
void RemotePageStream::push(std::string body, std::uint64_t page_count, const protocol::PageProjection* projection)
{
    // 仅在 DuckDB 已注册等待点时接受响应。锁内替换 body 和 page views，锁外回调，避免在状态锁上唤醒 DuckDB。
    std::vector<duckdb::InterruptState> waiters;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->needs_input()) {
            throw std::logic_error("RemoteSource input is not waiting for a response");
        }
        state_->body = std::move(body);
        state_->projection = projection;
        const auto framing_started = Clock::now();
        state_->pages = protocol::split_serialized_pages(state_->body);
        if (state_->pages.size() != page_count) {
            throw std::runtime_error("Trino RemoteSource token differs from the page count");
        }
        state_->work.framing += elapsed(framing_started);
        state_->take_waiters(waiters, state_->pages.size());
    }
    for (auto& waiter : waiters) waiter.Callback();
}

// 发布 EOS 并唤醒等待中的 DuckDB 读取。重复结束只改变完成状态，不会重复向执行线程投递旧响应。
void RemotePageStream::finish()
{
    // 标记 EOS 并唤醒可能阻塞的 DuckDB 读取；重复 finish 只影响是否还有 waiter。
    std::vector<duckdb::InterruptState> waiters;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        state_->complete = true;
        waiters.swap(state_->waiters);
    }
    for (auto& waiter : waiters) waiter.Callback();
}

// 接收本地 Parquet 扫描批次。该重载不经过 HTTP Page 帧，只校验投影布局并把已解码列交给同一等待协议。
void RemotePageStream::push(iceberg::ProjectedRows rows)
{
    // 本地扫描批次走同一等待/唤醒协议，但直接持有已解码列，避免再经过 HTTP Page 生命周期。
    protocol::require_projection_layout(rows.columns, state_->layout);
    std::vector<duckdb::InterruptState> waiters;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->needs_input() || rows.count == 0) {
            throw std::logic_error("DuckDB source cannot accept the local batch");
        }
        state_->pending.push_back({std::move(rows.columns), rows.count, 0});
        state_->reserved_rows = rows.count;
        state_->take_waiters(waiters, 1);
    }
    for (auto& waiter : waiters) waiter.Callback();
}

RemoteQueryPipeline::RemoteQueryPipeline(duckdb_connection connection, const std::string& sql,
                                         const std::vector<protocol::BlockType>& input_layout,
                                         const std::vector<protocol::BlockType>& output_layout, bool parallel)
    : output_layout_(output_layout), input_(connection, input_layout, 0, parallel), pipeline_(connection, sql) {}

}
