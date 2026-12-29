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

struct RemotePageStream::State {
    explicit State(std::vector<protocol::BlockType> types) : layout(std::move(types)) {}

    // 在 DuckDB 执行线程中推进当前 Page。无数据时保存 InterruptState 并返回 BLOCKED，取页线程 push 后负责唤醒。
    void read(duckdb::TableFunctionInput& input, duckdb::DataChunk& output)
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (position == row_count) {
            columns.clear();
            if (page_index == pages.size()) {
                pages.clear();
                std::string{}.swap(body);
                page_index = 0;
                if (complete) return;
                if (!input.interrupt_state || input.results_execution_mode != duckdb::AsyncResultsExecutionMode::TASK_EXECUTOR) {
                    throw duckdb::InternalException("RemoteSource requires asynchronous DuckDB execution");
                }
                waiters.push_back(*input.interrupt_state);
                work.peak_waiters = std::max(work.peak_waiters, waiters.size());
                input.async_result = duckdb::AsyncResultType::BLOCKED;
                std::function<void()> wake;
                wake.swap(input_needed);
                lock.unlock();
                if (wake) wake();
                return;
            }
            const auto decode_started = Clock::now();
            const auto page = pages[page_index++];
            columns = projection ? projection->decode(page) : protocol::decode_projection(page);
            protocol::require_projection_layout(columns, layout);
            row_count = std::visit([](const auto& column) { return column.size(); }, columns.front());
            position = 0;
            work.decode += elapsed(decode_started);
            ++work.pages;
        }
        // 字典或 RLE 的多个位置可能引用同一字符串，复制到 DuckDB 前限制展开后大小。
        const auto chunk_started = Clock::now();
        auto remaining = protocol::result_buffer_bytes;
        const auto capacity = std::min<std::size_t>(output.GetCapacity(), row_count - position);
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
        position += count;
        work.chunk += elapsed(chunk_started);
        work.rows += count;
    }

    const std::vector<protocol::BlockType> layout;
    std::mutex mutex;
    std::string body;
    std::vector<std::string_view> pages;
    const protocol::PageProjection* projection = nullptr;
    protocol::ProjectionPage columns;
    std::size_t page_index = 0;
    std::size_t row_count = 0;
    std::size_t position = 0;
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

// 无序 Join 和最终聚合允许两个 PipelineTask 轮流领取不同的 chunk。实际宽度仍受 DuckDB 线程和下游算子限制。
struct ParallelSource : duckdb::GlobalTableFunctionState {
    duckdb::idx_t MaxThreads() const override { return 2; }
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
                                   bool parallel)
    : connection_(connection), key_(binding_key(channel)), state_(std::make_shared<State>(std::move(layout)))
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

// 查询当前是否存在 DuckDB 等待点。锁只保护 waiter 句柄是否存在，不执行唤醒回调。
bool RemotePageStream::waiting() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return !state_->waiters.empty();
}

// 重新检查 waiter 和安装回调在同一把锁下完成，覆盖 step 返回到定时作业入队之间的通知窗口。
void RemotePageStream::wake_on_input(std::function<void()> wake)
{
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->complete) return;
        if (state_->waiters.empty()) {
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
        if (state_->waiters.empty() || state_->complete) {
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
        waiters.swap(state_->waiters);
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
        if (state_->waiters.empty() || state_->complete || rows.count == 0) {
            throw std::logic_error("DuckDB source cannot accept the local batch");
        }
        state_->columns = std::move(rows.columns);
        state_->row_count = rows.count;
        state_->position = 0;
        waiters.swap(state_->waiters);
    }
    for (auto& waiter : waiters) waiter.Callback();
}

RemoteQueryPipeline::RemoteQueryPipeline(duckdb_connection connection, const std::string& sql,
                                         const std::vector<protocol::BlockType>& input_layout,
                                         const std::vector<protocol::BlockType>& output_layout, bool parallel)
    : output_layout_(output_layout), input_(connection, input_layout, 0, parallel), pipeline_(connection, sql) {}

}
