// 扫描聚合下沉管线和自定义 DECIMAL 状态函数。
// DuckDB 聚合状态使用平凡可析构的 DecimalSum，状态内存由 DuckDB 分配器管理。

#include "task/scan_aggregation_pipeline.hpp"
#include "engine/expression_evaluator.hpp"

#include "task/decimal_sum.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace xduckdb::task {
namespace {

using namespace protocol;
using namespace plan;
using Op = ScalarExpression::Op;
using Kind = GroupedAggregationPlan::Aggregate::Kind;
using iceberg::ColumnType;

// 将 DuckDB vector 当前行标记为 NULL，并确保 validity 可写。
void set_null(duckdb_vector vector, idx_t row)
{
    duckdb_vector_ensure_validity_writable(vector);
    duckdb_validity_set_row_invalid(duckdb_vector_get_validity(vector), row);
}

template <typename T>
// 将不同宽度的整数或 HUGEINT 复制为未缩放 HUGEINT，NULL 原样传递。
void copy_unscaled(duckdb_data_chunk input, duckdb_vector source, duckdb_vector output)
{
    const auto* values = static_cast<const T*>(duckdb_vector_get_data(source));
    auto* result = static_cast<duckdb_hugeint*>(duckdb_vector_get_data(output));
    const auto count = duckdb_data_chunk_get_size(input);
    auto* validity = duckdb_vector_get_validity(source);
    for (idx_t row = 0; row < count; ++row) {
        if (validity && !duckdb_validity_row_is_valid(validity, row)) {
            set_null(output, row);
        } else if constexpr (std::is_same_v<T, duckdb_hugeint>) {
            result[row] = values[row];
        } else {
            result[row] = {static_cast<std::uint64_t>(values[row]), values[row] < 0 ? -1 : 0};
        }
    }
}

// xduckdb_unscaled 标量函数：把 DECIMAL 的内部整数表示统一为 HUGEINT。
void unscaled(duckdb_function_info info, duckdb_data_chunk input, duckdb_vector output)
{
    const auto source = duckdb_data_chunk_get_vector(input, 0);
    auto type = duckdb_vector_get_column_type(source);
    const auto storage = duckdb_decimal_internal_type(type);
    duckdb_destroy_logical_type(&type);
    switch (storage) {
        case DUCKDB_TYPE_SMALLINT: copy_unscaled<std::int16_t>(input, source, output); break;
        case DUCKDB_TYPE_INTEGER: copy_unscaled<std::int32_t>(input, source, output); break;
        case DUCKDB_TYPE_BIGINT: copy_unscaled<std::int64_t>(input, source, output); break;
        case DUCKDB_TYPE_HUGEINT: copy_unscaled<duckdb_hugeint>(input, source, output); break;
        default:
            duckdb_scalar_function_set_error(info, "XDuckDB unscaled value requires DECIMAL");
            return;
    }
}

// 将 DuckDB aggregate state 内存解释为 DecimalSum。
DecimalSum& aggregate_state(duckdb_aggregate_state state)
{
    return *reinterpret_cast<DecimalSum*>(state);
}

// 聚合更新回调：逐行累加非 NULL 值，并把溢出转换为 DuckDB 函数错误。
void update_sum(duckdb_function_info info, duckdb_data_chunk input, duckdb_aggregate_state* states)
{
    const auto source = duckdb_data_chunk_get_vector(input, 0);
    const auto* values = static_cast<const duckdb_hugeint*>(duckdb_vector_get_data(source));
    try {
        const auto count = duckdb_data_chunk_get_size(input);
        auto* validity = duckdb_vector_get_validity(source);
        for (idx_t row = 0; row < count; ++row) {
            if (!validity || duckdb_validity_row_is_valid(validity, row)) {
                aggregate_state(states[row]).add({values[row].upper, values[row].lower});
            }
        }
    } catch (const std::exception& failure) {
        duckdb_aggregate_function_set_error(info, failure.what());
    }
}

// 聚合 combine 回调：合并多个局部 DecimalSum 状态。
void combine_sum(duckdb_function_info info, duckdb_aggregate_state* source, duckdb_aggregate_state* target,
                 idx_t count)
{
    try {
        for (idx_t row = 0; row < count; ++row) {
            aggregate_state(target[row]).combine(aggregate_state(source[row]));
        }
    } catch (const std::exception& failure) {
        duckdb_aggregate_function_set_error(info, failure.what());
    }
}

template <bool Average>
// Finalize 回调：序列化 PARTIAL SUM/AVG 状态为 VARBINARY，空状态输出 NULL。
void finalize_sum(duckdb_function_info info, duckdb_aggregate_state* states, duckdb_vector output,
                  idx_t count, idx_t offset)
{
    try {
        for (idx_t row = 0; row < count; ++row) {
            if (const auto bytes = aggregate_state(states[row]).serialize(Average)) {
                duckdb_vector_assign_string_element_len(output, offset + row, bytes->data(), bytes->size());
            } else {
                set_null(output, offset + row);
            }
        }
    } catch (const std::exception& failure) {
        duckdb_aggregate_function_set_error(info, failure.what());
    }
}

template <bool Average>
// 注册 PARTIAL SUM 或 AVG 的 DuckDB 聚合函数，状态大小固定为 DecimalSum。
void register_sum(duckdb_connection connection, const char* name)
{
    static_assert(std::is_trivially_destructible_v<DecimalSum>);
    auto function = duckdb_create_aggregate_function();
    auto input = duckdb_create_logical_type(DUCKDB_TYPE_HUGEINT);
    auto output = duckdb_create_logical_type(DUCKDB_TYPE_BLOB);
    duckdb_aggregate_function_set_name(function, name);
    duckdb_aggregate_function_add_parameter(function, input);
    duckdb_aggregate_function_set_return_type(function, output);
    duckdb_aggregate_function_set_special_handling(function);
    duckdb_aggregate_function_set_functions(function, [](duckdb_function_info) -> idx_t { return sizeof(DecimalSum); },
        [](duckdb_function_info, duckdb_aggregate_state state) { new (state) DecimalSum; },
        update_sum, combine_sum, finalize_sum<Average>);
    const auto status = duckdb_register_aggregate_function(connection, function);
    duckdb_destroy_logical_type(&input);
    duckdb_destroy_logical_type(&output);
    duckdb_destroy_aggregate_function(&function);
    if (status != DuckDBSuccess) {
        throw std::runtime_error("Could not register the XDuckDB decimal aggregation");
    }
}

// 将有符号 Int128 转为十进制文本，供生成整数 SQL 字面量使用。
std::string integer_text(Int128 value)
{
    using Unsigned = unsigned __int128;
    auto magnitude = (static_cast<Unsigned>(static_cast<std::uint64_t>(value.high)) << 64) | value.low;
    if (value.high < 0) magnitude = Unsigned{0} - magnitude;
    std::string text;
    do {
        text += static_cast<char>('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude != 0);
    if (value.high < 0) text += '-';
    std::reverse(text.begin(), text.end());
    return text;
}

// 生成可安全放入 SQL 的整数字面量。
std::string integer_literal(Int128 value)
{
    return "'" + integer_text(value) + "'::HUGEINT";
}

// 按 DECIMAL 刻度把未缩放整数转换为带小数的 SQL 文本。
std::string scaled(const std::string& value, std::uint8_t shift)
{
    if (!shift) return value;
    return '(' + value + " * '1" + std::string(shift, '0') + "'::HUGEINT)";
}

// 向 SQL 列表追加一项。
void append_item(std::string& list, const std::string& value)
{
    if (!list.empty()) list += ", ";
    list += value;
}

class ExpressionBinder {
public:
    ExpressionBinder(const std::vector<iceberg::ColumnProjection>& columns, bool parquet)
        : columns_(columns), parquet_(parquet) {}

    std::optional<UnscaledSql> numeric(const ScalarExpression& expression) const
    {
        return bind_unscaled_sql(expression, [&](const ScalarExpression& input) -> std::optional<UnscaledSql> {
            const auto name = engine::column_name(input.channel);
            const auto& column = columns_.at(input.channel);
            switch (column.type) {
                case ColumnType::decimal: return UnscaledSql{
                    parquet_ ? "xduckdb_unscaled(" + name + ")" : name + "::HUGEINT", column.precision};
                case ColumnType::integer: return UnscaledSql{name + "::HUGEINT", 10};
                case ColumnType::bigint: return UnscaledSql{name + "::HUGEINT", 19};
                default: return std::nullopt;
            }
        });
    }

    std::optional<std::string> predicate(const ScalarExpression& expression) const
    {
        const auto& args = expression.arguments;
        if (expression.operation == Op::conjunction || expression.operation == Op::disjunction) {
            std::string terms;
            const auto* separator = expression.operation == Op::conjunction ? " AND " : " OR ";
            for (const auto& term : args) {
                const auto bound = predicate(term);
                if (!bound) return std::nullopt;
                if (!terms.empty()) terms += separator;
                terms += '(' + *bound + ')';
            }
            if (terms.empty()) return std::nullopt;
            return '(' + terms + ')';
        }
        if (expression.operation == Op::is_null && args.at(0).operation == Op::input) {
            return engine::column_name(args[0].channel) + " IS NULL";
        }
        if (expression.operation == Op::input && columns_.at(expression.channel).type == ColumnType::boolean) {
            return engine::column_name(expression.channel);
        }
        if (expression.operation == Op::in && args.size() >= 2 && args.front().operation == Op::input) {
            const auto channel = args.front().channel;
            const auto input = column(channel);
            if (!input) return std::nullopt;
            std::string values;
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (args[i].operation != Op::constant) return std::nullopt;
                const auto value = constant(args[i].constant, columns_.at(channel).type);
                if (!value) return std::nullopt;
                append_item(values, *value);
            }
            return *input + " IN (" + values + ')';
        }
        const auto op = expression.operation;
        if (op != Op::equal && op != Op::less && op != Op::less_equal) return std::nullopt;
        const auto lhs = comparable(args.at(0), args.at(1));
        const auto rhs = comparable(args.at(1), args.at(0));
        if (!lhs || !rhs) return std::nullopt;
        return *lhs + (op == Op::equal ? " = " : op == Op::less ? " < " : " <= ") + *rhs;
    }

    std::optional<std::string> domain(const ScanDomain& domain) const
    {
        const auto input = column(domain.channel);
        if (!input) return std::nullopt;
        std::string alternatives = domain.null_allowed ? *input + " IS NULL" : "FALSE";
        for (const auto& range : domain.ranges) {
            const auto type = columns_[domain.channel].type;
            const auto lower = constant(range.lower, type);
            const auto upper = constant(range.upper, type);
            if (!lower || !upper) return std::nullopt;
            std::string condition;
            // 有界比较的 NULL 在 WHERE 自然被排除。单点区间只比较一次。
            const bool has_lower = !std::holds_alternative<std::monostate>(range.lower);
            const bool has_upper = !std::holds_alternative<std::monostate>(range.upper);
            if (!has_lower && !has_upper) {
                condition = *input + " IS NOT NULL";
            } else if (range.include_lower && range.include_upper && lower == upper) {
                condition = *input + " = " + *lower;
            } else {
                if (has_lower) condition = *input + (range.include_lower ? " >= " : " > ") + *lower;
                if (has_upper) {
                    if (!condition.empty()) condition += " AND ";
                    condition += *input + (range.include_upper ? " <= " : " < ") + *upper;
                }
            }
            alternatives += " OR (" + condition + ')';
        }
        return '(' + alternatives + ')';
    }

private:
    std::optional<std::string> column(std::size_t channel) const
    {
        const auto name = engine::column_name(channel);
        const auto type = columns_.at(channel).type;
        // Trino 按字节比较字符串。Parquet 是 VARCHAR，远端聚合输入仍走原有绑定路径。
        if (type == ColumnType::varchar) {
            if (!parquet_) return std::nullopt;
            return "encode(" + name + ')';
        }
        if (type == ColumnType::date || type == ColumnType::boolean) return name;
        return numeric(ScalarExpression{Op::input, channel})->sql;
    }

    std::optional<std::string> constant(const ExpressionConstant& value, ColumnType type) const
    {
        if (std::holds_alternative<std::monostate>(value)) return "NULL";
        if (type == ColumnType::varchar) {
            const auto* text = std::get_if<std::string>(&value);
            if (!text || !parquet_) return std::nullopt;
            return iceberg::binary_literal(*text);
        }
        const auto* number = std::get_if<Int128>(&value);
        if (!number) return std::nullopt;
        if (type == ColumnType::boolean) return number->low == 0 ? "FALSE" : "TRUE";
        if (type != ColumnType::date || !parquet_) return integer_literal(*number);
        const auto days = engine::narrow_numeric(*number);
        if (days <= INT32_MIN || days >= INT32_MAX) return std::nullopt;
        return "(DATE '1970-01-01' + (" + std::to_string(days) + ")::INTEGER)";
    }

    std::optional<std::string> comparable(const ScalarExpression& value, const ScalarExpression& peer) const
    {
        if (value.operation == Op::input) return column(value.channel);
        if (value.operation == Op::constant && peer.operation == Op::input) {
            return constant(value.constant, columns_.at(peer.channel).type);
        }
        // 只下推直接列比较，避免改变可能报错的表达式求值顺序。
        return std::nullopt;
    }

    const std::vector<iceberg::ColumnProjection>& columns_;
    bool parquet_;
};

// 只处理无副作用的直接比较，不能拆开的表达式整组回退，避免改变异常和 NULL 语义。
std::optional<std::string> bind_filter(const ExpressionBinder& binder, const std::vector<ScanDomain>& domains,
                                       const std::optional<ScalarExpression>& filter)
{
    std::string sql = " WHERE TRUE";
    for (const auto& domain : domains) {
        const auto predicate = binder.domain(domain);
        if (!predicate) return std::nullopt;
        sql += " AND " + *predicate;
    }
    if (filter) {
        const auto predicate = binder.predicate(*filter);
        if (!predicate) return std::nullopt;
        sql += " AND (" + *predicate + ')';
    }
    return sql;
}

// 为可下推聚合选择 DuckDB 分组键表达式。VARCHAR 在 Parquet 路径使用 encode 保持字节比较，不支持的类型返回 nullopt。
std::optional<std::string> group_key(const iceberg::ColumnProjection& column, std::size_t channel, bool parquet)
{
    const auto name = engine::column_name(channel);
    switch (column.type) {
        case ColumnType::varchar: return parquet ? "encode(" + name + ')' : name;
        case ColumnType::bigint:
        case ColumnType::integer:
        case ColumnType::boolean: return name;
        case ColumnType::date: return parquet ? std::nullopt : std::optional<std::string>(name);
        case ColumnType::decimal: return std::nullopt;
    }
    return std::nullopt;
}

}

// 把无缩放 DECIMAL 表达式绑定为 DuckDB HUGEINT SQL；精度或移位无法安全表达时返回 nullopt，让上层回退专用路径。
std::optional<UnscaledSql> bind_unscaled_sql(const ScalarExpression& expr, const UnscaledInput& input)
{
    switch (expr.operation) {
        case Op::input: return input(expr);
        case Op::constant:
            if (const auto* number = std::get_if<Int128>(&expr.constant)) {
                const auto text = integer_text(*number);
                return UnscaledSql{"'" + text + "'::HUGEINT", static_cast<unsigned>(text.size() - (text[0] == '-'))};
            }
            if (std::holds_alternative<std::monostate>(expr.constant)) return UnscaledSql{"NULL::HUGEINT", 0};
            return std::nullopt;
        case Op::cast: {
            if (expr.reduce_scale) return std::nullopt;
            const auto value = bind_unscaled_sql(expr.arguments.at(0), input);
            if (!value || value->precision + expr.left_shift > expr.precision) return std::nullopt;
            return UnscaledSql{scaled(value->sql, expr.left_shift), value->precision + expr.left_shift};
        }
        case Op::add:
        case Op::subtract:
        case Op::multiply: {
            if (expr.reduce_scale) return std::nullopt;
            const auto left = bind_unscaled_sql(expr.arguments.at(0), input);
            const auto right = bind_unscaled_sql(expr.arguments.at(1), input);
            if (!left || !right) return std::nullopt;
            const auto a = left->precision + expr.left_shift;
            const auto b = right->precision + expr.right_shift;
            const bool multiply = expr.operation == Op::multiply;
            const auto precision = multiply ? a + b : std::max(a, b) + 1;
            // 只下推可用声明精度证明不会溢出的算术。
            if (precision > expr.precision) return std::nullopt;
            const char op = multiply ? '*' : expr.operation == Op::add ? '+' : '-';
            return UnscaledSql{'(' + scaled(left->sql, expr.left_shift) + ' ' + op + ' ' +
                scaled(right->sql, expr.right_shift) + ')', precision};
        }
        default: return std::nullopt;
    }
}

// 注册 unscaled 标量和 PARTIAL DECIMAL 聚合函数到当前连接。
void register_scan_aggregation_functions(duckdb_connection connection)
{
    auto function = duckdb_create_scalar_function();
    auto input = duckdb_create_logical_type(DUCKDB_TYPE_ANY);
    auto output = duckdb_create_logical_type(DUCKDB_TYPE_HUGEINT);
    duckdb_scalar_function_set_name(function, "xduckdb_unscaled");
    duckdb_scalar_function_add_parameter(function, input);
    duckdb_scalar_function_set_return_type(function, output);
    duckdb_scalar_function_set_special_handling(function);
    duckdb_scalar_function_set_function(function, unscaled);
    const auto status = duckdb_register_scalar_function(connection, function);
    duckdb_destroy_logical_type(&input);
    duckdb_destroy_logical_type(&output);
    duckdb_destroy_scalar_function(&function);
    if (status != DuckDBSuccess) throw std::runtime_error("Could not register the XDuckDB decimal scalar");
    register_sum<false>(connection, "xduckdb_partial_sum");
    register_sum<true>(connection, "xduckdb_partial_avg");
}

// 过滤放在 Iceberg 行组、分区及位置删除约束的外层，不改变 split 归属或投影通道。
std::optional<iceberg::ParquetQuery> bind_parquet_filter(const BigintScanPlan& plan)
{
    if (plan.columns.empty()) return std::nullopt;
    const auto bind = [&](const auto& domains, const auto& filter) -> std::optional<iceberg::ParquetQuery> {
        if (domains.empty() && !filter) return std::nullopt;
        const auto where = bind_filter(ExpressionBinder(plan.columns, true), domains, filter);
        if (!where) return std::nullopt;
        return iceberg::ParquetQuery{"SELECT *", *where};
    };
    if (plan.decimal_partial) return bind(plan.decimal_partial->constraints, plan.decimal_partial->filter);
    if (plan.grouped_aggregation && plan.grouped_aggregation->partial && plan.joins.empty() &&
        plan.remote_fragment.empty() && !plan.upstream_aggregation && !plan.finalize_local_aggregation) {
        return bind(plan.grouped_aggregation->constraints, plan.grouped_aggregation->filter);
    }
    return bind(plan.scan_constraints, plan.scan_filter);
}

static std::optional<ScanAggregationPlan> bind_partial(const GroupedAggregationPlan& group,
    const std::vector<iceberg::ColumnProjection>& columns, bool parquet)
{
    // 仅绑定可下推的 PARTIAL 分组聚合；任何表达式、HAVING 或非 DECIMAL 复杂状态都放弃下沉。
    if (columns.empty() || !group.partial || group.raw_input || group.keys.empty() ||
        group.aggregates.empty() || group.output_filter ||
        std::any_of(group.key_expressions.begin(), group.key_expressions.end(), [](const auto& key) { return key.has_value(); })) {
        return std::nullopt;
    }
    const ExpressionBinder expression(columns, parquet);
    std::vector<std::string> bindings;
    std::string keys;
    for (const auto channel : group.key_channels) {
        const auto key = group_key(columns.at(channel), channel, parquet);
        if (!key) return std::nullopt;
        bindings.push_back(*key);
        append_item(keys, *key);
    }
    for (const auto& aggregate : group.aggregates) {
        if (aggregate.kind == Kind::count) {
            if (aggregate.input && aggregate.input->operation != Op::input) return std::nullopt;
            bindings.push_back("count(" + (aggregate.input ? engine::column_name(aggregate.input->channel) : "*") + ')');
            continue;
        }
        if ((aggregate.kind != Kind::sum_decimal && aggregate.kind != Kind::avg_decimal) || !aggregate.input) {
            return std::nullopt;
        }
        const auto input = expression.numeric(*aggregate.input);
        if (!input) return std::nullopt;
        const auto* function = aggregate.kind == Kind::sum_decimal ? "xduckdb_partial_sum(" : "xduckdb_partial_avg(";
        bindings.push_back(function + input->sql + ')');
    }

    ScanAggregationPlan result;
    std::string output;
    for (const auto& binding : group.outputs) {
        if (binding.expression) return std::nullopt;
        append_item(output, bindings.at(binding.channel) + " AS " + engine::column_name(result.output.size()));
        result.output.push_back(binding.type);
    }
    if (output.empty()) return std::nullopt;
    result.query.select = "SELECT " + output;
    const auto filter = bind_filter(expression, group.constraints, group.filter);
    if (!filter) return std::nullopt;
    result.query.suffix = *filter + " GROUP BY " + keys;
    return result;
}

// 判断完整计划是否可使用扫描聚合 pipeline，Join、RemoteSource、TopN 等组合保持原路径。
std::optional<ScanAggregationPlan> ScanAggregationPlan::bind(const BigintScanPlan& plan)
{
    if (!plan.grouped_aggregation || !plan.joins.empty() || !plan.constant_rows.empty() ||
        !plan.remote_fragment.empty() || plan.remote_projection || plan.top_n_after_aggregation) {
        return std::nullopt;
    }
    return bind_partial(*plan.grouped_aggregation, plan.columns, true);
}

// 为 Join 输入中的 PARTIAL 聚合生成子查询 SQL，并要求输出布局完全一致。
std::optional<std::string> bind_partial_scan_input(const GroupedAggregationPlan& group,
    const std::vector<iceberg::ColumnProjection>& columns, const std::vector<BlockType>& output, std::string_view relation)
{
    if (const auto bound = bind_partial(group, columns, false); bound && bound->output == output) {
        return '(' + bound->query.select + " FROM " + std::string(relation) + bound->query.suffix + ')';
    }
    return std::nullopt;
}

// 用 Parquet 查询和已绑定聚合 SQL 构造流式 pipeline。
ScanAggregationPipeline::ScanAggregationPipeline(duckdb_connection connection, const iceberg::Split& split,
                                                 const BigintScanPlan& input, const PartitionValues& partitions,
                                                 const ScanAggregationPlan& plan)
    : plan_(plan)
{
    struct Prepared {
        duckdb_prepared_statement handle;
        ~Prepared() { duckdb_destroy_prepare(&handle); }
    };
    iceberg::ParquetInputMetrics metrics;
    duckdb_prepared_statement handle = iceberg::prepare_parquet_query(
        connection, split, input.columns, input.predicate, partitions, input.like, &plan.query, &metrics);
    Prepared statement{handle};
    if (statement.handle) {
        pipeline_.emplace(statement.handle);
    }
    input_metrics_.compressed_bytes = metrics.compressed_bytes;
    input_metrics_.selected_rows = metrics.selected_rows;
}

// 推进扫描聚合 pipeline；没有 pipeline 时表示已经结束。
ScanAggregationPipeline::Status ScanAggregationPipeline::step()
{
    if (!pipeline_) {
        return Status::finished;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto status = pipeline_->step();
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start);
    input_metrics_.read_ns += static_cast<std::uint64_t>(elapsed.count());
    return status;
}

// 按计划输出 Block 布局读取当前聚合 chunk。
iceberg::ProjectedRows ScanAggregationPipeline::output() const
{
    return pipeline_->output(plan_.output);
}

}
