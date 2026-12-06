#include "task/final_aggregation_pipeline.hpp"

#include "duckdb/catalog/catalog.hpp"
#include "duckdb/function/aggregate_function.hpp"
#include "duckdb/main/capi/capi_internal.hpp"
#include "duckdb/parser/parsed_data/create_aggregate_function_info.hpp"
#include "task/decimal_sum.hpp"

#include <algorithm>

namespace xduckdb::task {
namespace {

using namespace protocol;
using namespace plan;
using Kind = GroupedAggregationPlan::Aggregate::Kind;
using Op = ScalarExpression::Op;
constexpr auto merge_sum_name = "xduckdb_final_sum";
constexpr auto merge_avg_name = "xduckdb_final_avg";
constexpr auto merge_count_name = "xduckdb_final_count";

template <bool Average>
struct MergeDecimal {
    static bool IgnoreNull() { return true; }
    static void Initialize(DecimalSum& state) { state = DecimalSum{}; }

    template <class Input, class State, class Operator>
    static void Operation(State& state, const Input& value, duckdb::AggregateUnaryInput&)
    {
        try {
            state.merge({value.GetData(), value.GetSize()}, Average);
        } catch (const std::overflow_error& error) {
            throw duckdb::OutOfRangeException(error.what());
        }
    }

    template <class Input, class State, class Operator>
    static void ConstantOperation(State& state, const Input& value, duckdb::AggregateUnaryInput& input, duckdb::idx_t count)
    {
        for (duckdb::idx_t row = 0; row < count; ++row) {
            Operation<Input, State, Operator>(state, value, input);
        }
    }

    template <class State, class Operator>
    static void Combine(const State& source, State& target, duckdb::AggregateInputData&)
    {
        try {
            target.combine(source);
        } catch (const std::overflow_error& error) {
            throw duckdb::OutOfRangeException(error.what());
        }
    }

    template <class Result, class State>
    static void Finalize(State& state, Result& output, duckdb::AggregateFinalizeData& result)
    {
        try {
            if (const auto value = state.value(Average, 38)) {
                output = {value->high, value->low};
            } else {
                result.ReturnNull();
            }
        } catch (const std::overflow_error& error) {
            throw duckdb::OutOfRangeException(error.what());
        }
    }
};

struct MergeCount {
    static bool IgnoreNull() { return false; }
    static void Initialize(std::int64_t& state) { state = 0; }

    template <class Input, class State, class Operator>
    static void Operation(State& state, const Input& value, duckdb::AggregateUnaryInput& input)
    {
        if (!input.RowIsValid()) throw duckdb::InvalidInputException("Trino COUNT state cannot be NULL");
        add(state, value);
    }

    template <class Input, class State, class Operator>
    static void ConstantOperation(State& state, const Input& value, duckdb::AggregateUnaryInput& input, duckdb::idx_t count)
    {
        for (duckdb::idx_t row = 0; row < count; ++row) {
            Operation<Input, State, Operator>(state, value, input);
        }
    }

    template <class State, class Operator>
    static void Combine(const State& source, State& target, duckdb::AggregateInputData&)
    {
        add(target, source);
    }

    template <class Result, class State>
    static void Finalize(State& state, Result& output, duckdb::AggregateFinalizeData&) { output = state; }

private:
    static void add(std::int64_t& count, std::int64_t delta)
    {
        if (delta < 0 || __builtin_add_overflow(count, delta, &count)) {
            throw duckdb::OutOfRangeException("Invalid Trino COUNT state");
        }
    }
};

void register_aggregate(duckdb::ClientContext& client, const char* name, duckdb::AggregateFunction aggregate)
{
    aggregate.name = duckdb::Identifier(name);
    duckdb::CreateAggregateFunctionInfo info(std::move(aggregate));
    duckdb::Catalog::GetSystemCatalog(client).CreateFunction(client, info);
}

void append_item(std::string& list, const std::string& item)
{
    if (!list.empty()) list += ", ";
    list += item;
}

}

void FinalAggregationPlan::register_functions(duckdb_connection connection)
{
    auto& client = *reinterpret_cast<duckdb::Connection*>(connection)->context;
    using Aggregate = duckdb::AggregateFunction;
    using Type = duckdb::LogicalType;
    client.RunFunctionInTransaction([&] {
        register_aggregate(client, merge_sum_name,
            Aggregate::UnaryAggregate<DecimalSum, duckdb::string_t, duckdb::hugeint_t, MergeDecimal<false>>(Type::BLOB, Type::HUGEINT));
        register_aggregate(client, merge_avg_name,
            Aggregate::UnaryAggregate<DecimalSum, duckdb::string_t, duckdb::hugeint_t, MergeDecimal<true>>(Type::BLOB, Type::HUGEINT));
        register_aggregate(client, merge_count_name,
            Aggregate::UnaryAggregate<std::int64_t, std::int64_t, std::int64_t, MergeCount>(
                Type::BIGINT, Type::BIGINT, duckdb::FunctionNullHandling::SPECIAL_HANDLING));
    });
}

std::optional<FinalAggregationPlan> FinalAggregationPlan::bind(const BigintScanPlan& plan)
{
    if (plan.remote_fragment.empty() || !plan.grouped_aggregation || plan.remote_projection ||
        !plan.joins.empty() || plan.upstream_aggregation || plan.intermediate_aggregation ||
        plan.top_n_after_aggregation) {
        return std::nullopt;
    }
    return bind_group(*plan.grouped_aggregation, std::string(engine::RemotePageStream::function_name) + "(0)");
}

std::optional<FinalAggregationPlan> FinalAggregationPlan::bind_group(const GroupedAggregationPlan& group,
                                                                     const std::string& relation)
{
    if (group.partial || group.raw_input || group.keys.empty() || group.aggregates.empty() ||
        group.filter || group.output_filter || !group.constraints.empty() ||
        std::any_of(group.key_expressions.begin(), group.key_expressions.end(), [](const auto& key) { return key.has_value(); })) {
        return std::nullopt;
    }
    FinalAggregationPlan result;
    result.intermediate = group.keys;
    std::string keys;
    std::string select;
    for (std::size_t index = 0; index < group.key_channels.size(); ++index) {
        const auto key = engine::column_name(group.key_channels[index]);
        append_item(keys, key);
        append_item(select, key + " AS a" + std::to_string(index));
    }
    for (const auto& aggregate : group.aggregates) {
        if (!aggregate.input || aggregate.input->operation != Op::input) return std::nullopt;
        const auto channel = engine::column_name(aggregate.input->channel);
        const auto alias = " AS a" + std::to_string(result.intermediate.size());
        if (aggregate.kind == Kind::count) {
            append_item(select, std::string(merge_count_name) + '(' + channel + ')' + alias);
        } else if (aggregate.kind == Kind::sum_decimal || aggregate.kind == Kind::avg_decimal) {
            const auto* name = aggregate.kind == Kind::sum_decimal ? merge_sum_name : merge_avg_name;
            auto value = std::string(name) + '(' + channel + ')';
            // 未缩放整数。先校验 Trino 的精度，再转换为目标 Block 的整数宽度。
            if (aggregate.precision < 38) {
                value = "CAST(" + value + " AS DECIMAL(" + std::to_string(aggregate.precision) + ",0))";
                value = "CAST(" + value + (aggregate.precision <= 18 ? " AS BIGINT)" : " AS HUGEINT)");
            }
            append_item(select, value + alias);
        } else {
            return std::nullopt;
        }
        result.intermediate.push_back(aggregate.result_block);
    }
    result.sql = "SELECT " + select + " FROM " + relation + " GROUP BY " + keys;
    for (const auto& output : group.outputs) {
        auto expression = output.expression.value_or(ScalarExpression{Op::input, output.channel});
        result.output.push_back({output.type, std::move(expression)});
    }
    return result;
}

FinalAggregationPipeline::FinalAggregationPipeline(duckdb_connection connection, const FinalAggregationPlan& plan,
                                                   const std::vector<BlockType>& input_layout)
    : plan_(plan), input_(connection, input_layout), pipeline_(connection, plan.sql) {}

}
