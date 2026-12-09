#include "engine/query_pipeline.hpp"
#include "engine/duckdb_error.hpp"

#include "duckdb/main/capi/capi_internal.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/query_result_stream.hpp"
#include "duckdb/main/settings.hpp"

#include <optional>

namespace xduckdb::engine {
namespace {

[[noreturn]] void throw_query_error(const duckdb::ErrorData& error, std::string_view phase)
{
    const auto type = error.Type();
    if (type == duckdb::ExceptionType::OUT_OF_MEMORY) {
        check_duckdb_resource_error(DUCKDB_ERROR_OUT_OF_MEMORY, error.RawMessage().c_str(), phase);
    }
    if (type == duckdb::ExceptionType::OUT_OF_RANGE || type == duckdb::ExceptionType::DECIMAL ||
        type == duckdb::ExceptionType::CONVERSION) {
        throw std::overflow_error("Trino numeric result overflow");
    }
    throw std::runtime_error("DuckDB pipeline failed");
}

}

struct QueryPipeline::State {
    explicit State(duckdb_prepared_statement statement)
    {
        // 绑定参数由 C API 构造。仅此处依赖固定 DuckDB gitlink 的桥接类型。
        auto& prepared = *reinterpret_cast<duckdb::PreparedStatementWrapper*>(statement);
        auto query = prepared.statement->Submit(prepared.values);
        if (query->HasError()) {
            throw_query_error(query->GetErrorObject(), "pipeline submission");
        }
        stream = duckdb::make_uniq<duckdb::QueryResultStream<>>(std::move(query));
    }

    duckdb::unique_ptr<duckdb::QueryResultStream<>> stream;
    duckdb::unique_ptr<duckdb::DataChunk> chunk;
};

QueryPipeline::QueryPipeline(duckdb_prepared_statement statement)
    : state_(std::make_unique<State>(statement)) {}

QueryPipeline::QueryPipeline(duckdb_connection connection, const std::string& sql, Planning planning)
{
    // 流式输入的基数在编译时未知。保留 Coordinator 选择的 Join 树和 build/probe 方向。
    using Optimizer = duckdb::EnableOptimizerSetting;
    duckdb::Value previous;
    std::optional<duckdb::ScopedConfigSetting> optimizer_scope;
    if (planning == Planning::preserve_join_order) {
        auto& context = *reinterpret_cast<duckdb::Connection*>(connection)->context;
        auto lookup = context.TryGetCurrentUserSetting(Optimizer::SettingIndex, previous);
        const bool had_session_setting = lookup && lookup.GetScope() == duckdb::SettingScope::LOCAL;
        optimizer_scope.emplace(duckdb::ClientConfig::GetConfig(context), [](auto& config) {
            config.user_settings.SetUserSetting(Optimizer::SettingIndex, duckdb::Value::BOOLEAN(false));
        }, [had_session_setting, &previous](auto& config) {
            if (had_session_setting) {
                config.user_settings.SetUserSetting(Optimizer::SettingIndex, std::move(previous));
            } else {
                config.user_settings.ClearSetting(Optimizer::SettingIndex);
            }
        });
    }
    struct Prepared {
        duckdb_prepared_statement handle = nullptr;
        ~Prepared() { duckdb_destroy_prepare(&handle); }
    } statement;
    if (duckdb_prepare(connection, sql.c_str(), &statement.handle) != DuckDBSuccess) {
        const auto* prepared = reinterpret_cast<const duckdb::PreparedStatementWrapper*>(statement.handle);
        if (prepared && prepared->error_data.HasError()) throw_query_error(prepared->error_data, "pipeline preparation");
        throw std::runtime_error("Could not prepare the DuckDB pipeline");
    }
    state_ = std::make_unique<State>(statement.handle);
}

QueryPipeline::~QueryPipeline() = default;

QueryPipeline::Status QueryPipeline::step()
{
    using State = duckdb::QueryResultState;
    auto& stream = *state_->stream;
    auto& chunk = state_->chunk;
    auto status = stream.TryFetch(chunk);
    if (status == State::NOT_READY || status == State::NO_TASKS_AVAILABLE || status == State::BLOCKED) {
        status = stream.ExecuteTask();
        if (status == State::READY || status == State::FINISHED) {
            status = stream.TryFetch(chunk);
        }
    }
    switch (status) {
        case State::READY:
            chunk->Flatten();
            return Status::output;
        case State::FINISHED: return Status::finished;
        case State::NOT_READY: return Status::running;
        case State::NO_TASKS_AVAILABLE:
        case State::BLOCKED: return Status::waiting;
        case State::EXECUTION_ERROR: throw_query_error(stream.GetErrorObject(), "pipeline execution");
    }
    throw std::logic_error("Unknown DuckDB query state");
}

iceberg::ProjectedRows QueryPipeline::output(const std::vector<protocol::BlockType>& layout) const
{
    const auto& types = state_->stream->GetTypes();
    if (layout.size() != types.size()) {
        throw std::logic_error("DuckDB pipeline output width differs from the Trino plan");
    }
    using Block = protocol::BlockType;
    using Type = duckdb::LogicalTypeId;
    for (std::size_t channel = 0; channel < layout.size(); ++channel) {
        const auto type = types[channel].id();
        switch (layout[channel]) {
            case Block::long_array: if (type == Type::BIGINT) continue; break;
            case Block::variable_width: if (type == Type::BLOB || type == Type::VARCHAR) continue; break;
            case Block::int_array: if (type == Type::INTEGER) continue; break;
            case Block::int128_array: if (type == Type::HUGEINT) continue; break;
            case Block::bit_array: if (type == Type::BOOLEAN) continue; break;
        }
        throw std::logic_error("DuckDB pipeline output type differs from the Trino plan");
    }
    return read_projection_chunk(reinterpret_cast<duckdb_data_chunk>(state_->chunk.get()), layout);
}

}
