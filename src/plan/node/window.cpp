// Window 节点绑定：当前只接受已实现的 ROW_NUMBER/RANK/DENSE_RANK 和少量 COUNT 形态。

#include "plan/node/binding.hpp"

#include "engine/remote_page_stream.hpp"
#include "plan/expression/parser.hpp"
#include "plan/unsupported_fragment.hpp"
#include "plan/type/mapping.hpp"

namespace xduckdb::plan::detail {
namespace {

// 判断 SystemPartitioningHandle 是否为指定的本地 Window 分区函数。
bool system_partitioning(yyjson_val* handle, std::string_view kind, std::string_view function)
{
    const auto system = property(handle, "connectorHandle");
    return !present(handle, "catalogHandle") && yyjson_is_false(property(handle, "scaleWriters")) &&
        string_field(system, "@type") == "system:io.trino.sql.planner.SystemPartitioningHandle" &&
        string_field(system, "partitioning") == kind && string_field(system, "function") == function;
}

// 校验 Window 前的 LOCAL exchange 布局、分区键和符号直通关系。
void require_local_exchange(yyjson_val* node, const std::vector<ScanSymbol>& layout,
                            std::string_view kind, std::string_view function,
                            const std::vector<std::size_t>& keys = {})
{
    const auto scheme = property(node, "partitioningScheme");
    const auto partition = property(scheme, "partitioning");
    if (string_field(node, "scope") != "LOCAL" ||
        string_field(node, "type") != (function == "SINGLE" ? "GATHER" : "REPARTITION") ||
        !system_partitioning(property(partition, "handle"), kind, function) ||
        !yyjson_is_false(property(scheme, "replicateNullsAndAny")) || present(node, "orderingScheme") ||
        scan_symbols(scheme, "outputLayout") != layout ||
        (function == "HASH" ? hash_channels(partition, layout) != keys
                            : yyjson_arr_size(array_field(partition, "arguments")) != 0)) {
        throw std::invalid_argument("Unsupported Trino Window local exchange");
    }
    const auto inputs = only_element(node, "inputs");
    if (!yyjson_is_arr(inputs) || yyjson_arr_size(inputs) != layout.size()) {
        throw std::invalid_argument("Trino Window exchange differs from its input layout");
    }
    for (std::size_t channel = 0; channel < layout.size(); ++channel) {
        if (!(read_symbol(yyjson_arr_get(inputs, channel)) == layout[channel])) {
            throw std::invalid_argument("Trino Window exchange changes input symbols");
        }
    }
}

// 将受支持 Window 函数转换为 DuckDB 函数表达式，并校验帧、参数和函数 ID。
std::string window_function(yyjson_val* entry, const std::vector<ScanSymbol>& inputs)
{
    const auto resolved = property(entry, "resolvedFunction");
    const auto signature = property(resolved, "signature");
    const auto name = property(signature, "name");
    const auto function = string_field(name, "functionName");
    const auto frame = property(entry, "frame");
    if (string_field(resolved, "catalogHandle") != "system:normal:system" ||
        string_field(name, "catalogName") != "system" || string_field(name, "schemaName") != "builtin" ||
        string_field(signature, "returnType") != "bigint" ||
        !yyjson_is_false(property(entry, "ignoreNulls")) || !yyjson_is_false(property(entry, "distinct")) ||
        string_field(frame, "startType") != "UNBOUNDED_PRECEDING" || string_field(frame, "exclusion") != "NO_OTHERS" ||
        present(frame, "startValue") || present(frame, "endValue") ||
        present(frame, "sortKeyCoercedForFrameStartComparison") ||
        present(frame, "sortKeyCoercedForFrameEndComparison")) {
        throw UnsupportedFragment("Unsupported Trino window function or frame");
    }
    const auto full_partition = string_field(frame, "type") == "ROWS" &&
        string_field(frame, "endType") == "UNBOUNDED_FOLLOWING";
    const auto ranking_frame = string_field(frame, "type") == "RANGE" &&
        string_field(frame, "endType") == "CURRENT_ROW";
    const auto types = array_field(signature, "argumentTypes");
    const auto arguments = array_field(entry, "arguments");
    if (full_partition && function == "count" && string_field(resolved, "functionKind") == "AGGREGATE" &&
        string_field(resolved, "functionId") == "count<t>(t):bigint" &&
        yyjson_arr_size(types) == 1 && yyjson_equals_str(yyjson_arr_get_first(types), "boolean") &&
        yyjson_arr_size(arguments) == 1) {
        const auto argument = yyjson_arr_get_first(arguments);
        const auto symbol = read_symbol(argument);
        if (string_field(argument, "@type") == "reference" && symbol.type == "boolean") {
            return "count(" + engine::column_name(numeric_channel(inputs, symbol)) + ')';
        }
    }
    if ((function == "row_number" || function == "rank" || function == "dense_rank") &&
        (ranking_frame || (function == "row_number" && full_partition)) &&
        string_field(resolved, "functionKind") == "WINDOW" &&
        string_field(resolved, "functionId") == std::string(function) + "():bigint" &&
        yyjson_arr_size(types) == 0 && yyjson_arr_size(arguments) == 0) {
        return std::string(function) + "()";
    }
    throw UnsupportedFragment("Unsupported Trino window function or frame");
}

}

// 绑定 Window 节点及其前置换算 Exchange。
//
// 返回 nullopt 仅用于调用方需要尝试其他节点形态的情况；识别到 window 后，布局、分区完整性、
// 帧、函数和输出符号不合法时直接抛 invalid_argument 或 UnsupportedFragment。fragment/node 都在
// TaskUpdate JSON 生命周期内借用，生成的 WindowPlan 只包含已复制的列类型、通道、SQL 表达式和
// 投影，不持有 yyjson 指针。多输入分支会写入 result.grouped_remote_inputs，单输入分支则生成
// remote_projection；调用方应把返回的计划作为执行期唯一绑定结果。
std::optional<BigintScanPlan> bind_window(yyjson_val* fragment, yyjson_val* node, const std::vector<ScanSymbol>& layout)
{
    auto window = node;
    yyjson_val* project = nullptr;
    if (string_field(window, "@type") == "project") {
        project = property(property(window, "assignments"), "assignments");
        window = property(window, "source");
    }
    yyjson_val* predicate = nullptr;
    std::optional<ProjectionScope> scope;
    if (string_field(window, "@type") == "filter") {
        predicate = property(window, "predicate");
        window = property(window, "source");
        if (string_field(window, "@type") == "project") {
            const auto assignments = property(property(window, "assignments"), "assignments");
            scope.emplace(ProjectionScope{assignments, nullptr});
            window = property(window, "source");
        }
    }
    yyjson_val* repartition = nullptr;
    if (string_field(window, "@type") == "exchange") {
        const auto sources = array_field(window, "sources");
        if (yyjson_arr_size(sources) != 1) return std::nullopt;
        repartition = window;
        window = yyjson_arr_get_first(sources);
    }
    if (string_field(window, "@type") != "window") return std::nullopt;
    if (yyjson_arr_size(array_field(fragment, "partitionedSources")) != 0 ||
        yyjson_arr_size(array_field(window, "prePartitionedInputs")) != 0 ||
        uint_field(window, "preSortedOrderPrefix") != 0) {
        throw std::invalid_argument("Unsupported Trino Window partitioned input");
    }
    auto exchange = property(window, "source");
    if (string_field(exchange, "@type") != "exchange") {
        throw std::invalid_argument("Expected a local exchange before Trino Window");
    }
    const auto sources = array_field(exchange, "sources");
    const bool multi_input = yyjson_arr_size(sources) > 1;
    const auto scheme = property(exchange, "partitioningScheme");
    auto inputs = scan_symbols(scheme, "outputLayout");
    const auto source_width = inputs.size();
    const auto specification = property(window, "specification");
    const auto partitions = scan_symbols(specification, "partitionBy", true);
    std::vector<std::size_t> partition_keys;
    for (const auto symbol : partitions) {
        partition_keys.push_back(numeric_channel(inputs, symbol));
    }
    const bool global = partition_keys.empty();
    const auto kind = global ? "SINGLE" : "FIXED";
    const auto function = global ? "SINGLE" : "HASH";
    if (!system_partitioning(property(fragment, "partitioning"), kind, function)) {
        throw std::invalid_argument("Trino Window does not receive a complete partition in this Task");
    }
    BigintScanPlan result;
    if (multi_input) {
        if (global || !system_partitioning(property(property(scheme, "partitioning"), "handle"), kind, function) ||
            !yyjson_is_false(property(scheme, "replicateNullsAndAny"))) {
            throw std::invalid_argument("Unsupported multi-input Trino Window partitioning");
        }
        bind_multi_source_exchange(result, fragment, exchange, partitions, {}, false);
    } else {
        auto source = only_element(exchange, "sources");
        if (string_field(source, "@type") != "remoteSource" ||
            string_field(source, "exchangeType") != (global ? "GATHER" : "REPARTITION") ||
            present(source, "orderingScheme") || scan_symbols(source, "outputs") != inputs) {
            throw std::invalid_argument("Expected a matching unordered RemoteSource below Trino Window");
        }
        require_local_exchange(exchange, inputs, kind, function, partition_keys);
        result.remote_projection = remote_projection(source, inputs);
        result.source = string_field(source, "id");
    }

    std::string specification_sql;
    for (std::size_t key = 0; key < partition_keys.size(); ++key) {
        specification_sql += key == 0 ? "PARTITION BY " : ", ";
        specification_sql += engine::column_name(partition_keys[key]);
    }
    if (present(specification, "orderingScheme")) {
        const auto ordering = sort_keys(specification, inputs);
        if (!specification_sql.empty()) specification_sql += ' ';
        specification_sql += "ORDER BY ";
        for (std::size_t index = 0; index < ordering.size(); ++index) {
            if (index != 0) specification_sql += ", ";
            const auto& key = ordering[index];
            specification_sql += engine::column_name(key.channel);
            specification_sql += key.descending ? " DESC" : " ASC";
            specification_sql += key.nulls_first ? " NULLS FIRST" : " NULLS LAST";
        }
    }
    WindowPlan plan;
    plan.sql = "SELECT *";
    for (const auto input : inputs) {
        plan.input_layout.push_back(block_type(input.type));
    }
    plan.layout = plan.input_layout;
    const auto functions = property(window, "windowFunctions");
    if (!yyjson_is_obj(functions) || yyjson_obj_size(functions) == 0 ||
        yyjson_obj_size(functions) > max_bigint_channels - source_width) {
        throw std::invalid_argument("Unsupported Trino Window output width");
    }
    // 对外只使用绑定后的列序，SQL 不插入来自 PlanFragment 的标识符。
    constexpr std::string_view bigint_prefix = "6|bigint|";
    std::size_t index, count;
    yyjson_val *key, *entry;
    yyjson_obj_foreach(functions, index, count, key, entry) {
        const auto encoded = value_string(key, "windowFunctions");
        if (encoded.size() <= bigint_prefix.size() || encoded.substr(0, bigint_prefix.size()) != bigint_prefix) {
            throw std::invalid_argument("Invalid Trino Window result symbol");
        }
        const auto symbol = ScanSymbol{encoded.substr(bigint_prefix.size()), "bigint"};
        if (std::find(inputs.begin(), inputs.end(), symbol) != inputs.end()) {
            throw std::invalid_argument("Duplicate Trino Window result symbol");
        }
        const auto frame = property(entry, "frame");
        const auto call = window_function(entry, inputs);
        plan.sql += ", " + call + " OVER (" + specification_sql;
        if (string_field(frame, "type") == "ROWS") {
            if (!specification_sql.empty()) plan.sql += ' ';
            plan.sql += "ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING";
        }
        plan.sql += ')';
        plan.layout.push_back(BlockType::long_array);
        inputs.push_back(symbol);
    }
    plan.sql += " FROM " + std::string(engine::RemotePageStream::function_name) + "(0)";
    if (repartition) {
        require_local_exchange(repartition, inputs, "FIXED", "ROUND_ROBIN");
    }
    if (predicate) {
        plan.filter = decode_expression(predicate, "boolean", inputs, 0, scope ? &*scope : nullptr);
    }
    if (project || !scope) {
        plan.output = bind_projection(project, layout, inputs, {}, scope ? &*scope : nullptr);
    } else {
        plan.output = bind_projection(scope->assignments, layout, inputs);
    }
    result.window = std::move(plan);
    return result;
}

}
