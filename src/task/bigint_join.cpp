#include "task/bigint_join.hpp"

#include "engine/bigint_chunk.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace xduckdb::task {
namespace {

constexpr std::uint64_t max_input_rows = 262144;

struct Appender {
    duckdb_appender handle = nullptr;
    engine::DataChunk chunk;
    ~Appender() { duckdb_appender_destroy(&handle); }
};

std::string column(std::size_t channel)
{
    return "c" + std::to_string(channel);
}

void initialize_table(duckdb_connection connection, const char* name, std::size_t width, Appender& appender)
{
    auto sql = std::string("CREATE TEMP TABLE ") + name + " (";
    for (std::size_t channel = 0; channel < width; ++channel) {
        if (channel != 0) {
            sql += ", ";
        }
        sql += column(channel) + " BIGINT";
    }
    sql += ")";
    if (duckdb_query(connection, sql.c_str(), nullptr) != DuckDBSuccess ||
        duckdb_appender_create(connection, nullptr, name, &appender.handle) != DuckDBSuccess) {
        throw std::runtime_error("Could not initialize the DuckDB join input table");
    }
    std::vector<duckdb_logical_type> types(width);
    auto type = duckdb_create_logical_type(DUCKDB_TYPE_BIGINT);
    if (!type) {
        throw std::runtime_error("Could not create the DuckDB BIGINT type");
    }
    std::fill(types.begin(), types.end(), type);
    appender.chunk.handle = duckdb_create_data_chunk(types.data(), types.size());
    duckdb_destroy_logical_type(&type);
    if (!appender.chunk.handle) {
        throw std::runtime_error("Could not create a DuckDB join input chunk");
    }
}

}

struct BigintJoin::State {
    State(duckdb_connection connection, const protocol::BigintJoinPlan& input) : connection(connection), plan(input)
    {
        initialize_table(connection, "xduckdb_join_l", plan.left.width, appenders[0]);
        initialize_table(connection, "xduckdb_join_r", plan.right.width, appenders[1]);
    }

    ~State() { duckdb_destroy_result(&result); }

    void start()
    {
        for (auto& appender : appenders) {
            if (duckdb_appender_destroy(&appender.handle) != DuckDBSuccess) {
                throw std::runtime_error("Could not finish the DuckDB join input");
            }
        }
        std::string sql = "SELECT ";
        for (std::size_t index = 0; index < plan.projection.size(); ++index) {
            if (index != 0) {
                sql += ", ";
            }
            const auto channel = plan.projection[index];
            sql += channel < plan.left.width ? "l." + column(channel) : "r." + column(channel - plan.left.width);
        }
        sql += " FROM xduckdb_join_l l INNER JOIN xduckdb_join_r r ON l." + column(plan.left.key) + " = r." + column(plan.right.key);
        duckdb_prepared_statement prepared = nullptr;
        auto status = duckdb_prepare(connection, sql.c_str(), &prepared);
        if (status == DuckDBSuccess) {
            status = duckdb_execute_prepared_streaming(prepared, &result);
        }
        duckdb_destroy_prepare(&prepared);
        if (status != DuckDBSuccess) {
            throw std::runtime_error("DuckDB could not execute the partitioned BIGINT join");
        }
        started = true;
    }

    duckdb_connection connection;
    protocol::BigintJoinPlan plan;
    std::array<Appender, 2> appenders;
    duckdb_result result{};
    std::uint64_t rows = 0;
    bool started = false;
};

BigintJoin::BigintJoin(duckdb_connection connection, const protocol::BigintJoinPlan& plan)
    : state_(std::make_unique<State>(connection, plan)) {}

BigintJoin::~BigintJoin() = default;

void BigintJoin::append(bool left, const protocol::BigintPage& page)
{
    const auto& input = left ? state_->plan.left : state_->plan.right;
    if (state_->started || page.empty() || page.size() != input.width ||
        page.front().size() > max_input_rows - state_->rows ||
        std::any_of(page.begin(), page.end(), [&](const auto& column) { return column.size() != page.front().size(); })) {
        throw std::invalid_argument("BIGINT join input differs from its layout or exceeds the per-Task row limit");
    }
    state_->rows += page.front().size();
    auto& appender = state_->appenders[left ? 0 : 1];
    const auto chunk = appender.chunk.handle;
    const auto capacity = duckdb_vector_size();
    for (std::size_t start = 0; start < page.front().size(); start += capacity) {
        const auto count = std::min<std::size_t>(capacity, page.front().size() - start);
        duckdb_data_chunk_reset(chunk);
        for (std::size_t channel = 0; channel < page.size(); ++channel) {
            const auto vector = duckdb_data_chunk_get_vector(chunk, channel);
            auto* values = static_cast<std::int64_t*>(duckdb_vector_get_data(vector));
            duckdb_vector_ensure_validity_writable(vector);
            auto* validity = duckdb_vector_get_validity(vector);
            for (std::size_t row = 0; row < count; ++row) {
                const auto& value = page[channel][start + row];
                if (value) {
                    values[row] = *value;
                } else {
                    duckdb_validity_set_row_invalid(validity, row);
                }
            }
        }
        duckdb_data_chunk_set_size(chunk, count);
        if (duckdb_append_data_chunk(appender.handle, chunk) != DuckDBSuccess) {
            throw std::runtime_error("Could not append a DuckDB join input chunk");
        }
    }
}

std::optional<protocol::BigintPage> BigintJoin::next()
{
    if (!state_->started) {
        state_->start();
    }
    const engine::DataChunk chunk(duckdb_fetch_chunk(state_->result));
    if (!chunk.handle) {
        if (duckdb_result_error(&state_->result)) {
            throw std::runtime_error("DuckDB join failed while fetching a chunk");
        }
        return std::nullopt;
    }
    return engine::read_bigint_chunk(chunk.handle);
}

}
