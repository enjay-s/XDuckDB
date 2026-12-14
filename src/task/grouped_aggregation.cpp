// 本地分组聚合状态机。内存分组有固定上限和字节预算，超限可 spill 到 DuckDB，长 DECIMAL 保持逐行合并。

#include "task/grouped_aggregation.hpp"
#include "engine/expression_evaluator.hpp"
#include "engine/query_memory.hpp"

#include "engine/temporary_table.hpp"
#include "task/decimal_sum.hpp"
#include "task/resource_limit.hpp"

#include <algorithm>
#include <deque>
#include <iterator>
#include <stdexcept>
#include <unordered_map>

namespace xduckdb::task {
namespace {

using namespace protocol;
using namespace plan;
using Kind = GroupedAggregationPlan::Aggregate::Kind;
constexpr std::size_t memory_limit = 16 * 1024 * 1024;
constexpr std::size_t max_groups = 65536;

struct AggregateState {
    // 每组的聚合状态集合，顺序与 GroupedAggregationPlan.aggregates 对齐。
    DecimalSum decimal;
    std::int64_t count = 0;
    std::optional<std::int64_t> sum;
    std::optional<Int128> extreme;
};

// 判断聚合是否属于极值或 bool_or，这些状态在输出时保留可空 Int128。
bool is_extremum(Kind kind)
{
    return kind == Kind::min || kind == Kind::max || kind == Kind::bool_or;
}

// 判断聚合是否能安全进入哈希 spill；BIGINT SUM 需要逐行溢出检查，长 DECIMAL 也保留内存状态。
bool can_hash_spill(const GroupedAggregationPlan& plan)
{
    // BIGINT SUM 的每一步都检查溢出。长 DECIMAL 和序列化状态也需要保留逐行合并。
    return std::all_of(plan.aggregates.begin(), plan.aggregates.end(), [](const auto& aggregate) {
        switch (aggregate.kind) {
            case Kind::sum_bigint: return false;
            case Kind::sum_decimal:
            case Kind::avg_decimal: return aggregate.short_decimal_input;
            default: return true;
        }
    });
}

// 判断是否为 DECIMAL SUM/AVG。
bool is_decimal(Kind kind)
{
    return kind == Kind::sum_decimal || kind == Kind::avg_decimal;
}

// 按 MIN/MAX 语义更新有符号 128 位极值，NULL 不进入该函数。
void update_extremum(std::optional<Int128>& current, Int128 value, Kind kind)
{
    if (!current) {
        current = value;
        return;
    }
    const bool less = value.high == current->high ? value.low < current->low : value.high < current->high;
    const bool greater = value.high == current->high ? value.low > current->low : value.high > current->high;
    if (kind == Kind::min ? less : greater) {
        current = value;
    }
}

// 累加 BIGINT SUM 并检查溢出。
void add_bigint(std::optional<std::int64_t>& sum, std::int64_t value)
{
    std::int64_t result;
    if (__builtin_add_overflow(sum.value_or(0), value, &result)) {
        throw std::overflow_error("Trino BIGINT sum overflow");
    }
    sum = result;
}

// 增加 COUNT，负数或超过 int64 都视为协议或聚合溢出。
void increase_count(std::int64_t& count, std::int64_t delta)
{
    if (delta < 0 || __builtin_add_overflow(count, delta, &count)) {
        throw std::overflow_error("Invalid Trino COUNT state");
    }
}

// 将统一 Int128 值按目标输出列类型收窄，BOOLEAN/INTEGER/BIGINT 均执行范围检查。
void append_numeric(ProjectionColumn& column, const std::optional<Int128>& value)
{
    if (auto* wide = std::get_if<Int128Column>(&column)) {
        wide->push_back(value);
    } else if (auto* flags = std::get_if<BooleanColumn>(&column)) {
        if (value && (value->high != 0 || value->low > 1)) {
            throw std::invalid_argument("Invalid Trino BOOLEAN value");
        }
        flags->push_back(value ? std::optional<bool>(value->low != 0) : std::nullopt);
    } else if (auto* integers = std::get_if<Int32Column>(&column)) {
        if (value) {
            const auto number = engine::narrow_numeric(*value);
            if (number < INT32_MIN || number > INT32_MAX) {
                throw std::overflow_error("Trino value exceeds INTEGER");
            }
            integers->push_back(static_cast<std::int32_t>(number));
        } else {
            integers->push_back(std::nullopt);
        }
    } else {
        std::get<BigintColumn>(column).push_back(value ? std::optional<std::int64_t>(engine::narrow_numeric(*value)) : std::nullopt);
    }
}

}

struct GroupedAggregation::State {
    // 构造全局聚合或分组状态容器；空分组键表示只维护一个全局组。
    explicit State(const GroupedAggregationPlan& input, duckdb_database database, QueryMemoryLimit query_memory_limit)
        : plan(input), database(database), query_memory_limit(query_memory_limit)
    {
        if (plan.keys.empty()) {
            groups.try_emplace(std::string{}, plan.aggregates.size());
        }
    }

    using Groups = std::unordered_map<std::string, std::vector<AggregateState>>;
    using Group = std::pair<std::string, std::vector<AggregateState>>;

    struct Spill {
        explicit Spill(duckdb_database database, const GroupedAggregationPlan& plan, QueryMemoryLimit query_memory_limit)
            : hashed(can_hash_spill(plan)),
              typed_key(plan.keys.size() == 1 && plan.keys.front() != BlockType::variable_width)
        {
            if (hashed) {
                layout = plan.keys;
                for (const auto& aggregate : plan.aggregates) {
                    if (aggregate.input) {
                        const auto kind = aggregate.kind;
                        layout.push_back(kind == Kind::count ? (plan.partial || plan.raw_input ?
                            BlockType::bit_array : BlockType::long_array) :
                            is_decimal(kind) ? BlockType::long_array : aggregate.result_block);
                    }
                }
            } else {
                layout = {typed_key ? plan.keys.front() : BlockType::variable_width};
                layout.insert(layout.end(), plan.input_layout.begin(), plan.input_layout.end());
            }
            if (duckdb_connect(database, &connection) != DuckDBSuccess) {
                throw std::runtime_error("Could not open a DuckDB aggregation spill connection");
            }
            try {
                engine::apply_connection_operator_memory_limit(connection, query_memory_limit.operator_bytes);
                table.emplace(connection, "xduckdb_group_input", layout);
            } catch (...) {
                duckdb_disconnect(&connection);
                throw;
            }
        }

        ~Spill()
        {
            stream.reset();
            table.reset();
            duckdb_disconnect(&connection);
        }

        ProjectionPage batch() const
        {
            ProjectionPage columns;
            for (const auto type : layout) columns.push_back(empty_column(type));
            return columns;
        }

        void start(const GroupedAggregationPlan& plan)
        {
            table->finish();
            table.reset();
            if (!hashed) {
                // 同一组按插入顺序重放，保留 BIGINT SUM 的逐次溢出检查。
                stream.emplace(connection, "SELECT * FROM xduckdb_group_input ORDER BY c0, rowid", layout);
                return;
            }
            std::string keys;
            for (std::size_t i = 0; i < plan.keys.size(); ++i) {
                if (i != 0) keys += ", ";
                keys += engine::column_name(i);
            }
            auto sql = "SELECT " + keys;
            auto output = plan.keys;
            auto channel = plan.keys.size();
            for (const auto& aggregate : plan.aggregates) {
                const auto input = aggregate.input ? engine::column_name(channel++) : "*";
                switch (aggregate.kind) {
                    case Kind::count:
                        if (plan.partial || plan.raw_input) {
                            sql += ", count(" + input + ")";
                            output.push_back(BlockType::long_array);
                        } else {
                            sql += ", sum(" + input + ")";
                            output.push_back(BlockType::int128_array);
                        }
                        break;
                    case Kind::min:
                    case Kind::max:
                    case Kind::bool_or: {
                        const auto function = aggregate.kind == Kind::min ? "min" :
                            aggregate.kind == Kind::max ? "max" : "bool_or";
                        sql += ", " + std::string(function) + "(" + input + ")";
                        output.push_back(aggregate.result_block);
                        break;
                    }
                    case Kind::sum_decimal:
                    case Kind::avg_decimal:
                        sql += ", sum(" + input + "), count(" + input + ")";
                        output.push_back(BlockType::int128_array);
                        output.push_back(BlockType::long_array);
                        break;
                    case Kind::sum_bigint:
                        throw std::logic_error("Ordered BIGINT SUM cannot use hash aggregation");
                }
            }
            sql += " FROM xduckdb_group_input GROUP BY " + keys;
            stream.emplace(connection, sql, std::move(output));
        }

        bool has_row()
        {
            if (!chunk || row == chunk->count) {
                chunk = stream->next();
                row = 0;
                input.clear();
                if (chunk && !hashed) {
                    auto& columns = chunk->columns;
                    input.insert(input.end(), std::make_move_iterator(columns.begin() + 1),
                                 std::make_move_iterator(columns.end()));
                }
            }
            return chunk.has_value();
        }

        const bool hashed;
        const bool typed_key;
        std::vector<BlockType> layout;
        duckdb_connection connection = nullptr;
        std::optional<engine::TemporaryTable> table;
        std::optional<engine::ProjectionStream> stream;
        std::optional<iceberg::ProjectedRows> chunk;
        ProjectionPage input;
        std::size_t row = 0;
    };

    void bind_keys(ProjectionPage& keys, const ProjectionPage& columns, std::size_t row) const
    {
        for (std::size_t channel = 0; channel < plan.key_channels.size(); ++channel) {
            auto& key = keys[channel];
            if (!plan.key_expressions.empty() && plan.key_expressions[channel]) {
                std::visit([](auto& values) { values.clear(); }, key);
                const auto value = engine::evaluate_expression(*plan.key_expressions[channel], columns, row);
                if (auto* strings = std::get_if<VarcharColumn>(&key)) {
                    strings->push_back(std::holds_alternative<std::monostate>(value)
                        ? std::nullopt : std::optional<std::string_view>(std::get<std::string_view>(value)));
                } else {
                    append_numeric(key, std::holds_alternative<std::monostate>(value)
                        ? std::nullopt : std::optional<Int128>(std::get<Int128>(value)));
                }
            } else {
                std::visit([&](const auto& values) {
                    std::get<std::decay_t<decltype(values)>>(key).assign(1, values[row]);
                }, columns[plan.key_channels[channel]]);
            }
        }
    }

    void consume(const ProjectionPage& columns, std::size_t count)
    {
        if (output_started) {
            throw std::logic_error("Cannot add input after grouped aggregation started output");
        }
        require_projection_layout(columns, plan.input_layout);
        ProjectionPage keys;
        for (const auto type : plan.keys) keys.push_back(empty_column(type));
        for (std::size_t row = 0; row < count; ++row) {
            if (!accept(columns, row)) continue;
            if (!spill) {
                bind_keys(keys, columns, row);
                auto key = keys.empty() ? std::string{} : encode_projection(keys, 1);
                auto group = groups.find(key);
                if (group != groups.end()) {
                    accumulate(group->second, columns, row);
                    continue;
                }
                const auto bytes = key.capacity() + sizeof(Groups::value_type) + 64 +
                    plan.aggregates.size() * sizeof(AggregateState);
                if (groups.size() < max_groups && bytes <= memory_limit - group_bytes) {
                    auto& states = groups.try_emplace(std::move(key), plan.aggregates.size()).first->second;
                    group_bytes += bytes;
                    accumulate(states, columns, row);
                    continue;
                }
                start_spill();
            }
            append_spill(keys, columns, row, count);
            return;
        }
    }

    bool accept(const ProjectionPage& columns, std::size_t row) const
    {
        return !(plan.partial || plan.raw_input) || engine::matches_scan(plan.filter, plan.constraints, columns, row);
    }

    void start_spill()
    {
        if (!database) {
            throw ResourceLimitExceeded("Trino grouped aggregation reached its in-memory budget without a spill database");
        }
        // 保留有界的首批状态。后续由 DuckDB 管理，最终按键合并。
        spill = std::make_unique<Spill>(database, plan, query_memory_limit);
    }

    void append_hash_input(ProjectionPage& batch, const ProjectionPage& keys,
                           const ProjectionPage& columns, std::size_t row)
    {
        append_projection_row(batch, keys, 0);
        auto channel = keys.size();
        for (const auto& aggregate : plan.aggregates) {
            if (!aggregate.input) continue;
            auto& column = batch[channel++];
            const auto& input = *aggregate.input;
            if (aggregate.kind == Kind::count) {
                if (plan.partial || plan.raw_input) {
                    const auto value = engine::evaluate_expression(input, columns, row);
                    std::get<BooleanColumn>(column).push_back(std::holds_alternative<std::monostate>(value)
                        ? std::nullopt : std::optional<bool>(true));
                } else {
                    const auto value = std::get<BigintColumn>(columns[input.channel])[row];
                    if (!value) throw std::invalid_argument("Trino COUNT partial state cannot be NULL");
                    if (*value < 0) throw std::overflow_error("Invalid Trino COUNT state");
                    std::get<BigintColumn>(column).push_back(value);
                }
            } else {
                append_numeric(column, engine::evaluate_numeric(input, columns, row));
            }
        }
    }

    void append_spill(ProjectionPage& keys, const ProjectionPage& columns, std::size_t first,
                      std::size_t count)
    {
        auto batch = spill->batch();
        std::deque<std::string> key_storage;
        for (std::size_t row = first; row < count; ++row) {
            if (row != first && !accept(columns, row)) continue;
            bind_keys(keys, columns, row);
            if (spill->hashed) {
                append_hash_input(batch, keys, columns, row);
                continue;
            }
            if (spill->typed_key) {
                append_numeric(batch.front(), numeric_value(keys.front(), 0));
            } else {
                key_storage.push_back(encode_projection(keys, 1));
                std::get<VarcharColumn>(batch.front()).push_back(key_storage.back());
            }
            for (std::size_t channel = 0; channel < columns.size(); ++channel) {
                std::visit([&](const auto& values) {
                    std::get<std::decay_t<decltype(values)>>(batch[channel + 1]).push_back(values[row]);
                }, columns[channel]);
            }
        }
        spill->table->append(batch);
    }

    void accumulate(std::vector<AggregateState>& states, const ProjectionPage& columns, std::size_t row)
    {
        for (std::size_t index = 0; index < plan.aggregates.size(); ++index) {
            const auto& aggregate = plan.aggregates[index];
            auto& state = states[index];
            if (plan.partial || plan.raw_input || is_extremum(aggregate.kind)) {
                add_row(aggregate, state, columns, row);
            } else if (aggregate.kind == Kind::count) {
                const auto& value = std::get<BigintColumn>(columns[aggregate.input->channel])[row];
                if (!value) throw std::invalid_argument("Trino COUNT partial state cannot be NULL");
                increase_count(state.count, *value);
            } else if (aggregate.kind == Kind::sum_bigint) {
                const auto& value = std::get<BigintColumn>(columns[aggregate.input->channel])[row];
                if (value) add_bigint(state.sum, *value);
            } else {
                const auto& value = std::get<VarcharColumn>(columns[aggregate.input->channel])[row];
                if (value) state.decimal.merge(*value, aggregate.kind == Kind::avg_decimal);
            }
        }
    }

    static void add_row(const GroupedAggregationPlan::Aggregate& aggregate, AggregateState& state,
                        const ProjectionPage& columns, std::size_t row)
    {
        if (aggregate.kind == Kind::count) {
            const auto& input = aggregate.input;
            if (!input || !std::holds_alternative<std::monostate>(engine::evaluate_expression(*input, columns, row))) {
                increase_count(state.count, 1);
            }
        } else if (const auto value = engine::evaluate_numeric(*aggregate.input, columns, row)) {
            if (aggregate.kind == Kind::sum_bigint) {
                add_bigint(state.sum, engine::narrow_numeric(*value));
            } else if (is_extremum(aggregate.kind)) {
                update_extremum(state.extreme, *value, aggregate.kind);
            } else {
                state.decimal.add(*value);
            }
        }
    }

    std::optional<Group> next_group()
    {
        if (spill) {
            if (spill->has_row()) {
                if (spill->hashed) return merge_hash_group();
                if (spill->typed_key) {
                    const auto read = [&] { return numeric_value(spill->chunk->columns.front(), spill->row); };
                    const auto key = read();
                    auto column = empty_column(plan.keys.front());
                    append_numeric(column, key);
                    return replay_group(encode_projection({std::move(column)}, 1), [&] {
                        const auto next = read();
                        return key ? next && next->high == key->high && next->low == key->low : !next;
                    });
                }
                const auto read = [&] { return *std::get<VarcharColumn>(spill->chunk->columns.front())[spill->row]; };
                std::string key(read());
                return replay_group(key, [&] { return read() == key; });
            }
            spill.reset();
        }
        if (groups.empty()) return std::nullopt;
        auto group = groups.extract(groups.begin());
        return Group{std::move(group.key()), std::move(group.mapped())};
    }

    Group merge_hash_group()
    {
        const auto& columns = spill->chunk->columns;
        const auto row = spill->row++;
        ProjectionPage keys;
        for (const auto type : plan.keys) keys.push_back(empty_column(type));
        for (std::size_t channel = 0; channel < keys.size(); ++channel) {
            std::visit([&](const auto& values) {
                std::get<std::decay_t<decltype(values)>>(keys[channel]).push_back(values[row]);
            }, columns[channel]);
        }
        auto key = encode_projection(keys, 1);
        auto initial = groups.extract(key);
        auto states = initial.empty() ? std::vector<AggregateState>(plan.aggregates.size()) :
                                       std::move(initial.mapped());
        auto channel = keys.size();
        for (std::size_t index = 0; index < plan.aggregates.size(); ++index) {
            const auto kind = plan.aggregates[index].kind;
            const auto value = numeric_value(columns[channel++], row);
            auto& state = states[index];
            if (kind == Kind::count) {
                increase_count(state.count, engine::narrow_numeric(*value));
            } else if (is_decimal(kind)) {
                // 短 DECIMAL 的绝对值小于 10^18。INT64 行数以内，和可精确放入 HUGEINT。
                const auto count = *std::get<BigintColumn>(columns[channel++])[row];
                if (value) state.decimal.merge_sum(*value, count);
            } else if (value) {
                update_extremum(state.extreme, *value, kind);
            }
        }
        return {std::move(key), std::move(states)};
    }

    template <typename MatchesNext>
    Group replay_group(std::string key, const MatchesNext& same_group)
    {
        auto initial = groups.extract(key);
        auto states = initial.empty() ? std::vector<AggregateState>(plan.aggregates.size())
                                      : std::move(initial.mapped());
        do {
            accumulate(states, spill->input, spill->row++);
        } while (spill->has_row() && same_group());
        return {std::move(key), std::move(states)};
    }

    std::optional<iceberg::ProjectedRows> next(std::size_t limit)
    {
        output_storage.clear();
        if (!output_started) {
            output_started = true;
            if (spill) spill->start(plan);
        }
        ProjectionPage output;
        for (const auto& binding : plan.outputs) output.push_back(empty_column(binding.type));
        std::size_t count = 0;
        std::size_t bytes = 16 + 40 * output.size();
        for (; count < 1024;) {
            if (!pending) pending = next_group();
            if (!pending) break;
            const auto previous_storage_size = output_storage.size();
            ProjectionPage intermediate;
            if (!plan.keys.empty()) {
                output_storage.push_back(pending->first);
                intermediate = decode_projection(output_storage.back());
            }
            for (std::size_t index = 0; index < plan.aggregates.size(); ++index) {
                const auto& aggregate = plan.aggregates[index];
                const auto& state = pending->second[index];
                const auto average = aggregate.kind == Kind::avg_decimal;
                if (aggregate.kind == Kind::count) {
                    intermediate.emplace_back(BigintColumn{state.count});
                } else if (aggregate.kind == Kind::sum_bigint) {
                    intermediate.emplace_back(BigintColumn{state.sum});
                } else if (is_extremum(aggregate.kind)) {
                    auto column = empty_column(aggregate.result_block);
                    append_numeric(column, state.extreme);
                    intermediate.push_back(std::move(column));
                } else if (plan.partial) {
                    auto serialized = state.decimal.serialize(average);
                    VarcharColumn column{std::nullopt};
                    if (serialized) {
                        output_storage.push_back(std::move(*serialized));
                        column[0] = output_storage.back();
                    }
                    intermediate.emplace_back(std::move(column));
                } else {
                    auto column = empty_column(aggregate.precision <= 18 ? BlockType::long_array : BlockType::int128_array);
                    append_numeric(column, state.decimal.value(average, aggregate.precision));
                    intermediate.push_back(std::move(column));
                }
            }
            if (plan.output_filter && !engine::matches_scan(plan.output_filter, {}, intermediate, 0)) {
                output_storage.resize(previous_storage_size);
                pending.reset();
                continue;
            }
            ProjectionPage row;
            for (const auto& binding : plan.outputs) {
                if (binding.expression) {
                    auto column = empty_column(binding.type);
                    append_numeric(column, engine::evaluate_numeric(*binding.expression, intermediate, 0));
                    row.push_back(std::move(column));
                } else {
                    row.push_back(intermediate[binding.channel]);
                }
            }
            const auto size = projection_row_bytes(row, 0);
            if (bytes > limit || size > limit - bytes) {
                if (count == 0) throw std::invalid_argument("Grouped Trino row exceeds the output buffer");
                output_storage.resize(previous_storage_size);
                break;
            }
            bytes += size;
            append_projection_row(output, row, 0);
            ++count;
            pending.reset();
        }
        if (count == 0) return std::nullopt;
        return iceberg::ProjectedRows{std::move(output), count};
    }

    const GroupedAggregationPlan plan;
    duckdb_database database;
    QueryMemoryLimit query_memory_limit;
    Groups groups;
    std::size_t group_bytes = 0;
    std::unique_ptr<Spill> spill;
    std::optional<Group> pending;
    std::deque<std::string> output_storage;
    bool output_started = false;
};

// 构造聚合执行器，内部 State 持有分组表、spill 句柄和输出游标。
GroupedAggregation::GroupedAggregation(const GroupedAggregationPlan& plan, duckdb_database database,
                                     QueryMemoryLimit memory_limit)
    : state_(std::make_unique<State>(plan, database, memory_limit)) {}
GroupedAggregation::~GroupedAggregation() = default;

// 消费一个投影页并更新所有分组状态。
void GroupedAggregation::add(const iceberg::ProjectedRows& rows)
{
    state_->consume(rows.columns, rows.count);
}

// 消费无扫描输入的常量行，主要用于聚合常量或空输入语义。
void GroupedAggregation::add_constants(const std::vector<std::vector<plan::ExpressionConstant>>& rows)
{
    ProjectionPage columns;
    for (const auto type : state_->plan.input_layout) {
        columns.push_back(empty_column(type));
    }
    for (const auto& row : rows) {
        for (std::size_t channel = 0; channel < columns.size(); ++channel) {
            const auto& value = row.at(channel);
            auto& column = columns[channel];
            if (auto* strings = std::get_if<VarcharColumn>(&column)) {
                const auto* text = std::get_if<std::string>(&value);
                strings->push_back(text ? std::optional<std::string_view>(*text) : std::nullopt);
            } else {
                const auto* number = std::get_if<Int128>(&value);
                append_numeric(column, number ? std::optional<Int128>(*number) : std::nullopt);
            }
        }
    }
    state_->consume(columns, rows.size());
}

// 合并来自上游 Partial 聚合的序列化状态 Page。
void GroupedAggregation::merge(std::string_view page)
{
    const auto columns = decode_projection(page);
    const auto count = std::visit([](const auto& values) { return values.size(); }, columns.front());
    state_->consume(columns, count);
}

// 按字节上限产出下一批聚合结果，内部负责 spill 合并和输出分页。
std::optional<iceberg::ProjectedRows> GroupedAggregation::next(std::size_t byte_limit)
{
    return state_->next(byte_limit);
}

}
