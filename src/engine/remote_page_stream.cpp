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

std::chrono::nanoseconds elapsed(Clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
}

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

duckdb::ClientContext& context(duckdb_connection connection)
{
    return *reinterpret_cast<duckdb::Connection*>(connection)->context;
}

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
        const std::lock_guard<std::mutex> lock(mutex);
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
                waiter = *input.interrupt_state;
                input.async_result = duckdb::AsyncResultType::BLOCKED;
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
        std::size_t count = 0;
        for (; count < capacity; ++count) {
            const auto bytes = protocol::projection_row_bytes(columns, position + count);
            if (bytes > remaining) break;
            remaining -= bytes;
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
    std::optional<duckdb::InterruptState> waiter;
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

void read_source(duckdb::ClientContext&, duckdb::TableFunctionInput& input, duckdb::DataChunk& output)
{
    input.bind_data->Cast<BoundSource>().source->read(input, output);
}

}

void RemotePageStream::register_function(duckdb_connection connection)
{
    auto& client = context(connection);
    client.RunFunctionInTransaction([&] {
        duckdb::CreateTableFunctionInfo info(
            duckdb::TableFunction(function_name, {duckdb::LogicalType::BIGINT}, read_source, bind_source));
        duckdb::Catalog::GetSystemCatalog(client).CreateTableFunction(client, info);
    });
}

RemotePageStream::RemotePageStream(duckdb_connection connection, std::vector<protocol::BlockType> layout, std::size_t channel)
    : connection_(connection), key_(binding_key(channel)), state_(std::make_shared<State>(std::move(layout)))
{
    auto& states = *context(connection_).registered_state;
    if (states.Get<ConnectionSource>(key_)) {
        throw std::logic_error("A DuckDB Task input channel is already bound");
    }
    states.Insert(key_, duckdb::make_shared_ptr<ConnectionSource>(state_));
}

RemotePageStream::~RemotePageStream()
{
    context(connection_).registered_state->Remove(key_);
}

bool RemotePageStream::waiting() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->waiter.has_value();
}

std::size_t RemotePageStream::retained_page_bytes() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->body.size();
}

RemotePageWork RemotePageStream::work() const
{
    const std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->work;
}

void RemotePageStream::push(std::string body, std::uint64_t page_count, const protocol::PageProjection* projection)
{
    // 仅在 DuckDB 已注册等待点时接受响应。锁内替换 body 和 page views，锁外回调，避免在状态锁上唤醒 DuckDB。
    std::optional<duckdb::InterruptState> waiter;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->waiter || state_->complete) {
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
        waiter.swap(state_->waiter);
    }
    waiter->Callback();
}

void RemotePageStream::finish()
{
    // 标记 EOS 并唤醒可能阻塞的 DuckDB 读取；重复 finish 只影响是否还有 waiter。
    std::optional<duckdb::InterruptState> waiter;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        state_->complete = true;
        waiter.swap(state_->waiter);
    }
    if (waiter) waiter->Callback();
}

void RemotePageStream::push(iceberg::ProjectedRows rows)
{
    // 本地扫描批次走同一等待/唤醒协议，但直接持有已解码列，避免再经过 HTTP Page 生命周期。
    protocol::require_projection_layout(rows.columns, state_->layout);
    std::optional<duckdb::InterruptState> waiter;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->waiter || state_->complete || rows.count == 0) {
            throw std::logic_error("DuckDB source cannot accept the local batch");
        }
        state_->columns = std::move(rows.columns);
        state_->row_count = rows.count;
        state_->position = 0;
        waiter.swap(state_->waiter);
    }
    waiter->Callback();
}

RemoteQueryPipeline::RemoteQueryPipeline(duckdb_connection connection, const std::string& sql,
                                         const std::vector<protocol::BlockType>& input_layout,
                                         const std::vector<protocol::BlockType>& output_layout)
    : output_layout_(output_layout), input_(connection, input_layout), pipeline_(connection, sql) {}

}
