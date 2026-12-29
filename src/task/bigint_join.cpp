// Join SQL lowering 与本地 Join 执行。
// SQL 通道名来自内部计划，值字面量使用十六进制或绑定表达式，避免把 Trino 文本直接拼进 SQL。

#include "task/bigint_join.hpp"
#include "engine/expression_evaluator.hpp"

#include "engine/temporary_table.hpp"
#include "task/final_aggregation_pipeline.hpp"
#include "task/scan_aggregation_pipeline.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace xduckdb::task {
namespace {

using namespace protocol;
using namespace plan;
using engine::column_name;

// 将外连接 match filter 中已绑定的比较表达式转换为左右临时表列表达式。
std::string match_sql(const ScalarExpression& expression, std::size_t left_width, std::size_t right_width)
{
    using Op = ScalarExpression::Op;
    const auto operand = [&](const ScalarExpression& input) {
        if (input.operation != Op::input || input.channel >= left_width + right_width) {
            throw std::invalid_argument("Trino outer join comparison requires bound input symbols");
        }
        return input.channel < left_width ? "l." + column_name(input.channel) : "r." + column_name(input.channel - left_width);
    };
    if (expression.operation == Op::negate && expression.arguments.size() == 1) {
        return "NOT (" + match_sql(expression.arguments.front(), left_width, right_width) + ')';
    }
    if (expression.arguments.size() != 2 || (expression.operation != Op::equal &&
        expression.operation != Op::less && expression.operation != Op::less_equal)) {
        throw std::invalid_argument("Unsupported Trino outer join match predicate");
    }
    const auto operation = expression.operation == Op::equal ? " = " : expression.operation == Op::less ? " < " : " <= ";
    return operand(expression.arguments[0]) + operation + operand(expression.arguments[1]);
}

// 生成 Join 查询 SQL，支持 INNER、LEFT、RIGHT、FULL、CROSS 和 RIGHT SEMI。
std::string join_sql(const BigintJoinPlan& plan, const std::string& left_relation, const std::string& right_relation,
                     const std::vector<std::size_t>& channels, bool rename_columns, const std::string& residual = {},
                     bool right_semi = false)
{
    const auto column = [&](std::size_t channel) {
        return channel < plan.left.width ? "l." + column_name(channel) : "r." + column_name(channel - plan.left.width);
    };
    std::string sql = "SELECT ";
    for (std::size_t i = 0; i < channels.size(); ++i) {
        if (i != 0) sql += ", ";
        sql += column(channels[i]);
        if (rename_columns) sql += " AS " + column_name(i);
    }
    sql += " FROM " + (plan.left.distinct ? "(SELECT DISTINCT * FROM " + left_relation + ") l" : left_relation + " l");
    if (plan.null_aware_anti) {
        return sql + " WHERE l." + column_name(plan.left.keys.front()) + " NOT IN (SELECT r." +
            column_name(plan.right.keys.front()) + " FROM " + right_relation + " r)";
    }
    if (plan.left.keys.empty()) {
        sql += " CROSS JOIN " + right_relation + " r";
        if (!residual.empty()) sql += " WHERE " + residual;
        return sql;
    }
    if (right_semi) {
        sql += " JOIN BY (TYPE RIGHT_SEMI) ";
    } else {
        switch (plan.kind) {
            case BigintJoinPlan::Kind::inner: sql += " INNER JOIN "; break;
            case BigintJoinPlan::Kind::left: sql += " LEFT JOIN "; break;
            case BigintJoinPlan::Kind::right: sql += " RIGHT JOIN "; break;
            case BigintJoinPlan::Kind::full: sql += " FULL OUTER JOIN "; break;
        }
    }
    sql += right_relation + " r ON ";
    for (std::size_t i = 0; i < plan.left.keys.size(); ++i) {
        if (i != 0) sql += " AND ";
        sql += "l." + column_name(plan.left.keys[i]) + " = r." + column_name(plan.right.keys[i]);
    }
    if (plan.match_filter) {
        sql += " AND (" + match_sql(*plan.match_filter, plan.left.width, plan.right.width) + ')';
    }
    if (!residual.empty()) sql += (right_semi ? " AND (" + residual + ')' : " WHERE " + residual);
    return sql;
}

// 将可下推 residual 表达式转换为 SQL；无法安全转换时返回 nullopt，交回本地求值。
std::optional<std::string> residual_sql(const ScalarExpression& expr, const BigintJoinPlan& plan)
{
    using Op = ScalarExpression::Op;
    const auto operand = [&](const ScalarExpression& input) -> std::optional<std::string> {
        if (input.operation == Op::input) {
            const auto channel = input.channel;
            if (channel >= plan.left.width + plan.right.width) return std::nullopt;
            return channel < plan.left.width ? "l." + column_name(channel) : "r." + column_name(channel - plan.left.width);
        }
        if (input.operation != Op::constant) return std::nullopt;
        if (const auto* value = std::get_if<std::string>(&input.constant)) {
            // Trino VARCHAR 通过 Page 以字节序列传输，避免 SQL 转义和文本排序规则。
            constexpr char digits[] = "0123456789ABCDEF";
            std::string hex;
            hex.reserve(value->size() * 2);
            for (const unsigned char byte : *value) {
                hex += digits[byte >> 4];
                hex += digits[byte & 15];
            }
            return "from_hex('" + hex + "')";
        }
        if (std::holds_alternative<std::monostate>(input.constant)) return "NULL";
        // 此处只绑定无算术的比较项，不能改变 Trino 的溢出或短路语义。
        const auto number = bind_unscaled_sql(input, {});
        return number ? std::optional<std::string>(number->sql) : std::nullopt;
    };
    if (expr.operation == Op::conjunction || expr.operation == Op::disjunction) {
        const auto* op = expr.operation == Op::conjunction ? " AND " : " OR ";
        std::string result;
        for (const auto& argument : expr.arguments) {
            const auto term = residual_sql(argument, plan);
            if (!term) return std::nullopt;
            if (!result.empty()) result += op;
            result += *term;
        }
        return '(' + result + ')';
    }
    if (expr.operation == Op::negate && expr.arguments.size() == 1) {
        if (const auto term = residual_sql(expr.arguments.front(), plan)) return "NOT (" + *term + ')';
        return std::nullopt;
    }
    if (expr.operation == Op::in && expr.arguments.size() > 1) {
        const auto value = operand(expr.arguments.front());
        if (!value) return std::nullopt;
        std::string sql = *value + " IN (";
        for (std::size_t index = 1; index < expr.arguments.size(); ++index) {
            const auto item = operand(expr.arguments[index]);
            if (!item) return std::nullopt;
            if (index != 1) sql += ", ";
            sql += *item;
        }
        return sql + ')';
    }
    if ((expr.operation == Op::equal || expr.operation == Op::less || expr.operation == Op::less_equal) &&
        expr.arguments.size() == 2) {
        const auto left = operand(expr.arguments[0]);
        const auto right = operand(expr.arguments[1]);
        if (!left || !right) return std::nullopt;
        const auto* operation = expr.operation == Op::equal ? " = " : expr.operation == Op::less ? " < " : " <= ";
        return *left + operation + *right;
    }
    return std::nullopt;
}

// 判断分组键是否全部为直接输入通道，可用于简化 DISTINCT 或聚合 Join 输入。
bool direct_group_keys(const GroupedAggregationPlan& group)
{
    return group.keys.size() == group.key_channels.size() &&
           std::none_of(group.key_expressions.begin(), group.key_expressions.end(), [](const auto& key) { return key; });
}

// 只有首个 INNER JOIN 的原始广播键才可用于扫描；右侧另有聚合时，传输键不一定是 Join 键。
std::optional<std::size_t> broadcast_probe_key(const BigintScanPlan& plan)
{
    const auto& join = plan.joins.front();
    if (!join.left.fragment.empty() || join.right.fragment.empty() || !join.right.broadcast || plan.aggregate_join_right ||
        join.kind != BigintJoinPlan::Kind::inner || !plan.join_input_projection.empty() ||
        !plan.scan_output.empty() || plan.scan_filter || !plan.scan_constraints.empty() ||
        join.previous_output_on_right || join.null_aware_anti || join.left.keys.size() != 1 ||
        join.right.keys.size() != 1 || join.right.keys.front() >= join.right.layout.size() ||
        join.right.layout[join.right.keys.front()] != BlockType::long_array) return std::nullopt;
    const auto probe = join.left.keys.front();
    if (!plan.upstream_aggregation) {
        if (probe >= plan.columns.size() || plan.columns[probe].type != iceberg::ColumnType::bigint) return std::nullopt;
        return probe;
    }
    // 沿 PARTIAL 的直接分组键追溯到本地列，排除可能报错的计算表达式。
    const auto& group = *plan.upstream_aggregation;
    if (!group.partial || !direct_group_keys(group) || group.filter || !group.constraints.empty() ||
        probe >= group.outputs.size()) return std::nullopt;
    for (const auto& aggregate : group.aggregates) {
        if (aggregate.input && aggregate.input->operation != ScalarExpression::Op::input) return std::nullopt;
    }
    const auto& output = group.outputs[probe];
    if (output.expression || output.channel >= group.keys.size() || output.channel >= group.key_channels.size() ||
        output.type != BlockType::long_array) {
        return std::nullopt;
    }
    const auto channel = group.key_channels[output.channel];
    if (channel >= plan.columns.size() || plan.columns[channel].type != iceberg::ColumnType::bigint) return std::nullopt;
    return channel;
}

// 为分组聚合生成 DISTINCT 投影 SQL，仅保留可直接映射的键和输出通道。
std::optional<std::string> distinct_projection(const GroupedAggregationPlan& group, const std::vector<BlockType>& output,
                                               bool deduplicate = true)
{
    if (!direct_group_keys(group) || group.raw_input || group.filter || group.output_filter || !group.constraints.empty() ||
        !group.aggregates.empty() || group.key_channels.empty() || output.empty() || output.size() != group.outputs.size()) {
        return std::nullopt;
    }
    std::string sql = deduplicate ? "SELECT DISTINCT " : "SELECT ";
    std::vector<bool> used(group.key_channels.size());
    for (std::size_t index = 0; index < group.outputs.size(); ++index) {
        const auto& binding = group.outputs[index];
        if (binding.expression || binding.channel >= used.size()) return std::nullopt;
        const auto channel = group.key_channels.at(binding.channel);
        if (binding.type != output[index] || binding.type != group.input_layout.at(channel)) return std::nullopt;
        used[binding.channel] = true;
        if (index) sql += ", ";
        sql += column_name(channel) + " AS " + column_name(index);
    }
    // 移除未输出的键会错误合并不同的组。
    if (std::find(used.begin(), used.end(), false) != used.end()) return std::nullopt;
    return sql;
}

// 识别 RIGHT SEMI 所需的右表投影，避免把不参与匹配的列带入 Join。
std::optional<std::vector<std::size_t>> right_semi_projection(const BigintScanPlan& plan)
{
    if (plan.joins.size() != 1 || !plan.upstream_aggregation || !plan.grouped_aggregation || plan.aggregate_join_right ||
        plan.intermediate_aggregation || plan.finalize_local_aggregation || plan.top_n_after_aggregation ||
        !plan.constant_rows.empty()) return std::nullopt;
    const auto& join = plan.joins.front();
    const auto& before = *plan.upstream_aggregation;
    const auto& after = *plan.grouped_aggregation;
    if (!join.left.fragment.empty() || join.left.distinct || !join.right.broadcast ||
        join.kind != BigintJoinPlan::Kind::inner || join.null_aware_anti || join.previous_output_on_right || join.match_filter ||
        join.left.keys.empty() || !before.partial || !after.partial) return std::nullopt;
    if (!distinct_projection(before, join.left.layout)) return std::nullopt;

    auto projection = join.projection;
    std::vector<BlockType> input;
    for (auto& channel : projection) {
        if (channel < join.left.width) {
            const auto key = std::find(join.left.keys.begin(), join.left.keys.end(), channel);
            if (key == join.left.keys.end()) return std::nullopt;
            const auto right = join.right.keys.at(key - join.left.keys.begin());
            if (join.left.layout.at(channel) != BlockType::long_array ||
                join.right.layout.at(right) != BlockType::long_array) return std::nullopt;
            channel = join.left.width + right;
        }
        input.push_back(join.right.layout.at(channel - join.left.width));
    }
    if (after.input_layout != input) return std::nullopt;
    std::vector<BlockType> output;
    for (const auto& binding : after.outputs) output.push_back(binding.type);
    if (!distinct_projection(after, output)) return std::nullopt;

    // 匹配后的左键等于对应右键。最终去重消除左侧匹配次数的影响，因此只需判断是否存在一次匹配。
    return projection;
}

// 向 SQL select 列表追加一项并维护逗号分隔。
void append_item(std::string& list, const std::string& value)
{
    if (!list.empty()) list += ", ";
    list += value;
}

// 生成 Join 右侧的 FINAL 聚合输入 SQL，必要时先转换 DECIMAL 状态。
std::optional<std::string> final_join_input(const GroupedAggregationPlan& group, const std::vector<BlockType>& layout,
                                           const std::string& relation)
{
    const auto bound = FinalAggregationPlan::bind_group(group, relation);
    if (!bound || bound->output.size() != layout.size()) return std::nullopt;
    std::string projection;
    for (std::size_t index = 0; index < layout.size(); ++index) {
        const auto& output = bound->output[index];
        const auto& expression = *output.expression;
        if (expression.operation != ScalarExpression::Op::input || output.type != layout[index] ||
            output.type != bound->intermediate.at(expression.channel)) {
            return std::nullopt;
        }
        append_item(projection, "grouped.a" + std::to_string(expression.channel) + " AS " + column_name(index));
    }
    return "(SELECT " + projection + " FROM (" + bound->sql + ") grouped)";
}

// 将 BOOLEAN 比较表达式转换为 DuckDB SQL；不能安全 lowering 时返回 nullopt。
std::optional<std::string> boolean_sql(const ScalarExpression& input, const std::vector<BlockType>& layout)
{
    using Op = ScalarExpression::Op;
    switch (input.operation) {
        case Op::input:
            if (input.channel < layout.size() && layout[input.channel] == BlockType::bit_array) {
                return column_name(input.channel);
            }
            break;
        case Op::constant:
            if (std::holds_alternative<std::monostate>(input.constant)) return "NULL::BOOLEAN";
            if (const auto* value = std::get_if<Int128>(&input.constant); value && value->high == 0 && value->low <= 1) {
                return value->low ? "TRUE" : "FALSE";
            }
            break;
        case Op::negate:
            if (input.arguments.size() == 1) {
                if (const auto value = boolean_sql(input.arguments.front(), layout)) return "NOT (" + *value + ')';
            }
            break;
        case Op::coalesce: {
            std::string args;
            for (const auto& argument : input.arguments) {
                const auto value = boolean_sql(argument, layout);
                if (!value) return std::nullopt;
                append_item(args, *value);
            }
            if (!args.empty()) return "COALESCE(" + args + ')';
            break;
        }
        default: break;
    }
    return std::nullopt;
}

// 生成聚合前的 DISTINCT Join 输入，并用唯一行号支持后续 Join 或聚合绑定。
std::optional<std::string> distinct_join_input(const GroupedAggregationPlan& group,
                                              const std::vector<ProjectionBinding>& projection,
                                              const std::vector<BlockType>& layout, std::int64_t unique_id_base,
                                              const std::string& source)
{
    std::vector<BlockType> distinct_layout;
    for (const auto& binding : group.outputs) distinct_layout.push_back(binding.type);
    const auto distinct = distinct_projection(group, distinct_layout);
    if (!distinct || projection.size() != layout.size()) return std::nullopt;

    std::string columns;
    bool has_unique_id = false;
    for (std::size_t channel = 0; channel < projection.size(); ++channel) {
        const auto& binding = projection[channel];
        if (binding.type != layout[channel]) return std::nullopt;
        std::string value;
        if (!binding.expression) {
            if (has_unique_id || binding.type != BlockType::long_array) return std::nullopt;
            has_unique_id = true;
            value = "CASE WHEN row_id < " + std::to_string(unique_row_id_limit) + " THEN (" +
                std::to_string(unique_id_base) + ")::BIGINT + row_id ELSE error('Trino unique row ID overflow') END";
        } else if (binding.expression->operation == ScalarExpression::Op::input) {
            const auto input = binding.expression->channel;
            if (input >= distinct_layout.size() || distinct_layout[input] != binding.type) return std::nullopt;
            value = column_name(input);
        } else {
            if (binding.type != BlockType::bit_array) return std::nullopt;
            const auto flag = boolean_sql(*binding.expression, distinct_layout);
            if (!flag) return std::nullopt;
            value = *flag;
        }
        append_item(columns, value + " AS " + column_name(channel));
    }
    if (!has_unique_id) return std::nullopt;
    // ID 在 FINAL 去重之后生成。即使投影移除了原来的键，结果仍保留每个 distinct 组。
    return "(SELECT " + columns + " FROM (SELECT *, row_number() OVER () - 1 AS row_id FROM (" +
        *distinct + " FROM " + source + ") distinct_input) numbered_input)";
}

// 将 BOOLEAN count 聚合改写为 DuckDB 可执行的计数表达式。
bool bind_boolean_count_group(std::string& sql, std::vector<BlockType>& layout, const GroupedAggregationPlan& group)
{
    if (!direct_group_keys(group) || group.input_layout != layout || group.keys.empty() || group.aggregates.empty() ||
        group.outputs.empty() || group.output_filter || !group.constraints.empty()) {
        return false;
    }
    std::string keys;
    std::string select;
    std::vector<BlockType> intermediate = group.keys;
    for (std::size_t index = 0; index < group.keys.size(); ++index) {
        const auto channel = group.key_channels[index];
        if (channel >= layout.size() || layout[channel] != group.keys[index]) return false;
        append_item(keys, column_name(channel));
        append_item(select, column_name(channel) + " AS " + column_name(index));
    }
    for (const auto& aggregate : group.aggregates) {
        using Kind = GroupedAggregationPlan::Aggregate::Kind;
        std::string value;
        if (aggregate.kind == Kind::bool_or && aggregate.input && aggregate.result_block == BlockType::bit_array) {
            const auto input = boolean_sql(*aggregate.input, layout);
            if (!input) return false;
            value = "bool_or(" + *input + ')';
        } else if (aggregate.kind == Kind::count && (group.partial || group.raw_input) &&
                   !aggregate.input && aggregate.result_block == BlockType::long_array) {
            value = "count(*)";
        } else {
            return false;
        }
        append_item(select, value + " AS " + column_name(intermediate.size()));
        intermediate.push_back(aggregate.result_block);
    }
    std::string filter;
    if (group.filter) {
        if (!group.partial && !group.raw_input) return false;
        const auto predicate = boolean_sql(*group.filter, layout);
        if (!predicate) return false;
        filter = " WHERE " + *predicate;
    }
    std::vector<BlockType> output;
    std::string projection;
    for (const auto& binding : group.outputs) {
        if (binding.expression || binding.channel >= intermediate.size() || binding.type != intermediate[binding.channel]) {
            return false;
        }
        append_item(projection, column_name(binding.channel) + " AS " + column_name(output.size()));
        output.push_back(binding.type);
    }
    sql = "SELECT " + projection + " FROM (SELECT " + select + " FROM (" + sql + ") input" + filter +
        " GROUP BY " + keys + ") grouped";
    layout = std::move(output);
    return true;
}

// 把 PARTIAL 聚合合并到 Join pipeline SQL，确保输出通道与最终计划一致。
void bind_partial_aggregation(JoinPipelinePlan& plan, const GroupedAggregationPlan& group)
{
    if (!group.partial || group.input_layout != plan.output) return;
    if (group.aggregates.empty()) {
        std::vector<BlockType> layout;
        for (const auto& binding : group.outputs) layout.push_back(binding.type);
        if (const auto select = distinct_projection(group, layout)) {
            plan.sql = *select + " FROM (" + plan.sql + ") joined";
            plan.output = std::move(layout);
            plan.partial_aggregation = true;
            ++plan.aggregations;
        }
        return;
    }
    if (!group.keys.empty() || !direct_group_keys(group) || group.raw_input || group.filter || group.output_filter ||
        !group.constraints.empty()) return;
    std::vector<std::string> aggregates;
    for (const auto& aggregate : group.aggregates) {
        using Kind = GroupedAggregationPlan::Aggregate::Kind;
        if ((aggregate.kind != Kind::sum_decimal && aggregate.kind != Kind::avg_decimal) || !aggregate.input) return;
        const auto value = bind_unscaled_sql(*aggregate.input, [&](const ScalarExpression& input) -> std::optional<UnscaledSql> {
            const auto type = plan.output.at(input.channel);
            if (!input.precision || (type != BlockType::long_array && type != BlockType::int128_array)) {
                return std::nullopt;
            }
            return UnscaledSql{column_name(input.channel) + "::HUGEINT", input.precision};
        });
        if (!value) return;
        const auto* function = aggregate.kind == Kind::sum_decimal ? "xduckdb_partial_sum(" : "xduckdb_partial_avg(";
        aggregates.push_back(function + value->sql + ')');
    }
    std::string output;
    std::vector<BlockType> layout;
    for (const auto& binding : group.outputs) {
        if (binding.expression || binding.type != BlockType::variable_width) return;
        if (!output.empty()) output += ", ";
        output += aggregates.at(binding.channel);
        layout.push_back(binding.type);
    }
    if (output.empty()) return;
    plan.sql = "SELECT " + output + " FROM (" + plan.sql + ") joined";
    plan.output = std::move(layout);
    plan.partial_aggregation = true;
    ++plan.aggregations;
}

}

struct BigintJoin::State {
    State(duckdb_connection connection, const plan::BigintJoinPlan& input) : connection(connection), plan(input)
    {
        const bool outer = plan.kind != BigintJoinPlan::Kind::inner;
        if ((plan.left.keys.empty() && outer) || plan.left.keys.size() != plan.right.keys.size() ||
            (plan.null_aware_anti && (plan.left.keys.size() != 1 || outer || plan.filter ||
                std::any_of(plan.projection.begin(), plan.projection.end(), [&](auto key) { return key >= plan.left.width; }))) ||
            std::any_of(plan.left.keys.begin(), plan.left.keys.end(), [&](auto key) { return key >= plan.left.width; }) ||
            std::any_of(plan.right.keys.begin(), plan.right.keys.end(), [&](auto key) { return key >= plan.right.width; })) {
            throw std::invalid_argument("Invalid DuckDB join key layout");
        }
        if (plan.left.layout.empty()) plan.left.layout.assign(plan.left.width, BlockType::long_array);
        if (plan.right.layout.empty()) plan.right.layout.assign(plan.right.width, BlockType::long_array);
        tables[0].emplace(connection, "xduckdb_join_l", plan.left.layout);
        tables[1].emplace(connection, "xduckdb_join_r", plan.right.layout);
        auto layout = plan.projection;
        if (plan.filter) {
            // 剩余谓词可能引用不在输出中的列，按左右输入的原通道顺序绑定。
            layout.clear();
            for (std::size_t channel = 0; channel < plan.left.width + plan.right.width; ++channel) {
                layout.push_back(channel);
            }
        }
        query_channels = std::move(layout);
        for (const auto channel : query_channels) {
            output_types.push_back(channel < plan.left.width ? plan.left.layout.at(channel)
                : plan.right.layout.at(channel - plan.left.width));
        }
    }

    void start()
    {
        for (auto& table : tables) {
            table->finish();
        }
        const auto sql = join_sql(plan, "xduckdb_join_l", "xduckdb_join_r", query_channels, false);
        stream.emplace(connection, sql, output_types);
    }

    duckdb_connection connection;
    plan::BigintJoinPlan plan;
    std::array<std::optional<engine::TemporaryTable>, 2> tables;
    std::vector<std::size_t> query_channels;
    std::vector<BlockType> output_types;
    std::optional<engine::ProjectionStream> stream;
    bool scalar_right_seen = false;
};

// 构造两块 Join 输入临时表并保存计划，执行由后续 append/next 驱动。
BigintJoin::BigintJoin(duckdb_connection connection, const plan::BigintJoinPlan& plan)
    : state_(std::make_unique<State>(connection, plan)) {}

BigintJoin::~BigintJoin() = default;

// 写入左或右输入页；CROSS JOIN 的右输入必须是单行标量。
void BigintJoin::append(bool left, const protocol::ProjectionPage& page)
{
    const auto& input = left ? state_->plan.left : state_->plan.right;
    require_projection_layout(page, input.layout);
    const auto rows = std::visit([](const auto& column) { return column.size(); }, page.front());
    if (!left && input.keys.empty() && rows != 0) {
        if (rows != 1 || state_->scalar_right_seen) {
            throw std::invalid_argument("Trino CROSS JOIN requires a scalar right input");
        }
        state_->scalar_right_seen = true;
    }
    state_->tables[left ? 0 : 1]->append(page);
}

// 首次读取时启动 DuckDB Join 查询；若存在本地 filter，则在输出页上继续求值。
std::optional<iceberg::ProjectedRows> BigintJoin::next()
{
    if (!state_->stream) {
        state_->start();
    }
    auto rows = state_->stream->next();
    if (!rows || !state_->plan.filter) {
        return rows;
    }
    const auto& page = rows->columns;
    std::vector<std::size_t> selected;
    selected.reserve(rows->count);
    for (std::size_t row = 0; row < rows->count; ++row) {
        const auto match = engine::evaluate_numeric(*state_->plan.filter, page, row);
        if (match && match->low != 0) {
            selected.push_back(row);
        }
    }
    ProjectionPage output;
    output.reserve(state_->plan.projection.size());
    for (const auto channel : state_->plan.projection) {
        output.push_back(std::visit([&](const auto& values) -> ProjectionColumn {
            std::decay_t<decltype(values)> projected;
            projected.reserve(selected.size());
            for (const auto row : selected) {
                projected.push_back(values[row]);
            }
            return projected;
        }, page[channel]));
    }
    return iceberg::ProjectedRows{std::move(output), selected.size()};
}

// 广播侧物化表使用稳定内部名称，避免同一 Task 内多次 Join 名称冲突。
std::string JoinPipelinePlan::broadcast_table_name(std::size_t channel)
{
    return "xduckdb_broadcast_" + std::to_string(channel);
}

// 将连续 Join 和可选聚合绑定为单条 DuckDB SQL；任一安全前提不满足则返回 nullopt。
std::optional<JoinPipelinePlan> JoinPipelinePlan::bind(const BigintScanPlan& plan, bool partial_aggregation,
                                                       std::int64_t unique_id_base, bool final_aggregation)
{
    if (plan.joins.empty()) return std::nullopt;
    JoinPipelinePlan result;
    const auto semi_projection = partial_aggregation ? right_semi_projection(plan) : std::nullopt;
    // 同一 Fragment 的 Task 可能先消费不同的广播。先接收所有广播可解除彼此的确认依赖。
    result.materialize_broadcasts = std::count_if(plan.joins.begin(), plan.joins.end(),
        [](const auto& join) { return join.right.broadcast; }) > 1 ||
        std::any_of(plan.joins.begin(), plan.joins.end(),
            [](const auto& join) { return join.right.broadcast && join.left.keys.empty(); });
    const auto source = [&](const JoinInput& input) {
        const auto channel = result.sources.size();
        result.sources.push_back(input);
        if (result.materializes(channel)) return broadcast_table_name(channel);
        return std::string(engine::RemotePageStream::function_name) + '(' + std::to_string(channel) + ')';
    };
    auto first = plan.joins.front().left;
    std::string preceding;
    if (plan.upstream_aggregation && !plan.aggregate_join_right) {
        const auto& upstream = *plan.upstream_aggregation;
        if (!plan.join_input_projection.empty() || !plan.scan_output.empty() || plan.scan_filter ||
            !plan.scan_constraints.empty()) {
            return std::nullopt;
        }
        const auto output_layout = first.layout;
        first.layout = upstream.input_layout;
        first.width = first.layout.size();
        if (partial_aggregation && upstream.partial && first.fragment.empty()) {
            const auto relation = source(first);
            if (const auto select = distinct_projection(upstream, output_layout, !semi_projection)) {
                preceding = '(' + *select + " FROM " + relation + ')';
            } else if (const auto aggregate = bind_partial_scan_input(upstream, plan.columns, output_layout, relation)) {
                preceding = *aggregate;
                result.probe_key = broadcast_probe_key(plan);
            }
        } else if (final_aggregation && !upstream.partial && !first.fragment.empty()) {
            if (const auto aggregate = final_join_input(upstream, output_layout, source(first))) {
                preceding = *aggregate;
            }
        }
        if (preceding.empty()) return std::nullopt;
        result.aggregate_input = true;
        ++result.aggregations;
    } else {
        preceding = source(first);
        if (partial_aggregation && (result.materialize_broadcasts || plan.joins.size() == 1)) {
            result.probe_key = broadcast_probe_key(plan);
        }
    }
    for (std::size_t index = 0; index < plan.joins.size(); ++index) {
        const auto& join = plan.joins[index];
        if (join.left.keys.empty() && (!join.right.broadcast || join.previous_output_on_right ||
            (index == 0 && plan.aggregate_join_right))) {
            return std::nullopt;
        }
        const auto residual = join.filter ? residual_sql(*join.filter, join) : std::optional<std::string>("");
        if (!residual) return std::nullopt;
        std::string incoming;
        if (index == 0 && plan.upstream_aggregation && plan.aggregate_join_right) {
            const auto& group = *plan.upstream_aggregation;
            const bool project_input = !plan.join_input_projection.empty();
            if (!(project_input ? partial_aggregation : final_aggregation) ||
                group.partial || join.previous_output_on_right || join.right.fragment.empty() ||
                !plan.output_projection.empty()) {
                return std::nullopt;
            }
            auto remote = join.right;
            remote.layout = group.input_layout;
            remote.width = remote.layout.size();
            const auto relation = source(remote);
            auto right = project_input
                ? distinct_join_input(group, plan.join_input_projection, join.right.layout, unique_id_base, relation)
                : final_join_input(group, join.right.layout, relation);
            if (!right) return std::nullopt;
            incoming = std::move(*right);
            result.aggregate_input = true;
            ++result.aggregations;
        } else {
            incoming = source(join.previous_output_on_right ? join.left : join.right);
        }
        const auto& left = join.previous_output_on_right ? incoming : preceding;
        const auto& right = join.previous_output_on_right ? preceding : incoming;
        result.sql = join_sql(join, left, right, semi_projection ? *semi_projection : join.projection, true,
                              *residual, semi_projection.has_value());
        preceding = '(' + result.sql + ')';
    }
    const auto& last = plan.joins.back();
    for (const auto channel : last.projection) {
        result.output.push_back(channel < last.left.width ? last.left.layout.at(channel)
            : last.right.layout.at(channel - last.left.width));
    }
    if (partial_aggregation && plan.grouped_aggregation && !plan.top_n_after_aggregation && plan.constant_rows.empty()) {
        if (plan.intermediate_aggregation && plan.finalize_local_aggregation && plan.grouped_aggregation->partial) {
            auto sql = result.sql;
            auto output = result.output;
            if (bind_boolean_count_group(sql, output, *plan.intermediate_aggregation) &&
                bind_boolean_count_group(sql, output, *plan.finalize_local_aggregation) &&
                bind_boolean_count_group(sql, output, *plan.grouped_aggregation)) {
                result.sql = std::move(sql);
                result.output = std::move(output);
                result.partial_aggregation = true;
                result.aggregations += 3;
            }
        } else if (!plan.intermediate_aggregation && !plan.finalize_local_aggregation) {
            bind_partial_aggregation(result, *plan.grouped_aggregation);
        }
    }
    return result;
}

// 创建 Join pipeline，非物化 RemoteSource 注册为 DuckDB 表函数输入。
JoinPipeline::JoinPipeline(duckdb_connection connection, const JoinPipelinePlan& plan) : plan_(plan)
{
    sources_.resize(plan.sources.size());
    for (std::size_t channel = 0; channel < plan.sources.size(); ++channel) {
        if (!plan.materializes(channel)) {
            // Join 的流式输入无顺序要求。广播只接收一份数据，各 reader 分领不同 chunk。
            std::optional<std::size_t> key;
            if (channel == 1 && plan.probe_key) key = plan.sources[channel].keys.front();
            sources_[channel] = std::make_unique<engine::RemotePageStream>(
                connection, plan.sources[channel].layout, channel, true, key);
        }
    }
    pipeline_.emplace(connection, plan.sql, engine::QueryPipeline::Planning::preserve_join_order);
}

// 统计仍被 RemotePageStream 保留的序列化页字节，供节点内存指标和背压判断。
std::size_t JoinPipeline::retained_page_bytes() const
{
    std::size_t bytes = 0;
    for (const auto& source : sources_) {
        if (source) bytes += source->retained_page_bytes();
    }
    return bytes;
}

// 汇总所有 RemoteSource 当前可推进的取页工作。
engine::RemotePageWork JoinPipeline::input_work() const
{
    engine::RemotePageWork work;
    for (const auto& source : sources_) {
        if (source) work += source->work();
    }
    return work;
}

// 任一 RemoteSource 尚未就绪时，Join pipeline 应等待而不是空转。
bool JoinPipeline::waiting() const
{
    return std::any_of(sources_.begin(), sources_.end(), [](const auto& source) { return source && source->waiting(); });
}

}
