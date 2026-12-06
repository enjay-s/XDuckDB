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

    void read(duckdb::TableFunctionInput& input, duckdb::DataChunk& output)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        while (position == row_count) {
            columns.clear();
            if (page_index == pages.size()) {
                pages.clear();
                body.clear();
                page_index = 0;
                if (complete) return;
                if (!input.interrupt_state || input.results_execution_mode != duckdb::AsyncResultsExecutionMode::TASK_EXECUTOR) {
                    throw duckdb::InternalException("RemoteSource requires asynchronous DuckDB execution");
                }
                waiter = *input.interrupt_state;
                input.async_result = duckdb::AsyncResultType::BLOCKED;
                return;
            }
            columns = protocol::decode_projection(pages[page_index++]);
            protocol::require_projection_layout(columns, layout);
            row_count = std::visit([](const auto& column) { return column.size(); }, columns.front());
            position = 0;
        }
        // 字典或 RLE 的多个位置可能引用同一字符串，复制到 DuckDB 前限制展开后大小。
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
    }

    const std::vector<protocol::BlockType> layout;
    std::mutex mutex;
    std::string body;
    std::vector<std::string_view> pages;
    protocol::ProjectionPage columns;
    std::size_t page_index = 0;
    std::size_t row_count = 0;
    std::size_t position = 0;
    std::optional<duckdb::InterruptState> waiter;
    bool complete = false;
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

void RemotePageStream::push(std::string body, std::uint64_t page_count)
{
    std::optional<duckdb::InterruptState> waiter;
    {
        const std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->waiter || state_->complete) {
            throw std::logic_error("RemoteSource input is not waiting for a response");
        }
        state_->body = std::move(body);
        state_->pages = protocol::split_serialized_pages(state_->body);
        if (state_->pages.size() != page_count) {
            throw std::runtime_error("Trino RemoteSource token differs from the page count");
        }
        waiter.swap(state_->waiter);
    }
    waiter->Callback();
}

void RemotePageStream::finish()
{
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

}
