// Aggregation 节点绑定：区分 PARTIAL/FINAL、分组键、DECIMAL 状态、本地 Exchange 和多源 RemoteInput。
// 所有布局校验都在计划绑定阶段完成，执行阶段只消费不可变 BigintScanPlan。

#include "plan/node/binding.hpp"

#include "plan/expression/parser.hpp"
#include "plan/function/aggregate.hpp"
#include "plan/type/mapping.hpp"

#include <unordered_set>

namespace xduckdb::plan::detail {

namespace {

// 校验 DISTINCT 聚合仅包含一个 BIGINT 分组键且没有预聚合或 groupingId。
void require_distinct(yyjson_val* node, std::string_view column)
{
    const auto grouping = property(node, "groupingSets");
    if (bigint_symbol(only_element(grouping, "groupingKeys")) != column ||
        uint_field(grouping, "groupingSetCount") != 1 ||
        yyjson_arr_size(array_field(grouping, "globalGroupingSets")) != 0 ||
        yyjson_arr_size(array_field(node, "preGroupedSymbols")) != 0 ||
        present(node, "groupIdSymbol")) {
        throw std::invalid_argument("Expected a single BIGINT DISTINCT key");
    }
}

// 提取单 BIGINT SUM 的输入符号，并校验它不是带过滤、排序或多 grouping set 的复杂聚合。
std::string_view sum_input(yyjson_val* node, std::string_view output, bool grouped)
{
    const auto aggregations = property(node, "aggregations");
    const auto key = "6|bigint|" + std::string(output);
    const auto function = property(aggregations, key.c_str());
    const auto resolved = property(function, "resolvedFunction");
    const auto argument = only_element(function, "arguments");
    const auto grouping = property(node, "groupingSets");
    if (yyjson_obj_size(aggregations) != 1 || string_field(resolved, "functionId") != "sum(bigint):bigint" ||
        string_field(resolved, "catalogHandle") != "system:normal:system" ||
        string_field(argument, "@type") != "reference" || !yyjson_is_false(property(function, "distinct")) ||
        present(function, "filter") || present(function, "orderingScheme") || present(function, "mask") ||
        yyjson_arr_size(array_field(grouping, "groupingKeys")) != (grouped ? 1 : 0) ||
        uint_field(grouping, "groupingSetCount") != 1 || present(node, "groupIdSymbol") ||
        yyjson_arr_size(array_field(node, "preGroupedSymbols")) != 0) {
        throw std::invalid_argument("Expected one unfiltered BIGINT sum");
    }
    const auto globals = array_field(grouping, "globalGroupingSets");
    const auto global = yyjson_arr_get_first(globals);
    if (grouped ? yyjson_arr_size(globals) != 0 :
        (yyjson_arr_size(globals) != 1 || !yyjson_is_uint(global) || yyjson_get_uint(global) != 0)) {
        throw std::invalid_argument("Unsupported BIGINT sum grouping sets");
    }
    return bigint_symbol(argument);
}

// 从聚合输出 wire key 恢复类型前缀和符号名，确保输出类型与声明一致。
ScanSymbol aggregate_symbol(yyjson_val* key, std::string_view type)
{
    const auto wire_key = value_string(key, "aggregate symbol");
    const auto prefix = std::to_string(type.size()) + "|" + std::string(type) + "|";
    if (wire_key.substr(0, prefix.size()) != prefix || wire_key.size() == prefix.size()) {
        throw std::invalid_argument("Trino aggregate output differs from its declared type");
    }
    return {wire_key.substr(prefix.size()), type};
}

}

// 绑定聚合链中的多输入 LOCAL exchange，递归解析子 Fragment 并登记 RemoteSource 投影。
//
// root、exchange 及其子节点都归属于本次 TaskUpdate 解码出的 yyjson 文档；调用方必须保证
// 绑定期间文档仍然存活。catalog_id 是借用字符串，函数不会保存它或其中的 string_view。
// 成功时返回与 exchange outputLayout 等长的符号布局，并把每个分支的 RemoteInput 追加到
// plan.grouped_remote_inputs。无法识别为该聚合形态时抛 invalid_argument；嵌套聚合只接受
// allow_nested 明确放行的 PARTIAL/FINAL 组合，重复 node/fragment 或递归布局不一致也 fail fast。
std::vector<ScanSymbol> bind_multi_source_exchange(BigintScanPlan& plan, yyjson_val* root, yyjson_val* exchange,
                                             const std::vector<ScanSymbol>& keys, std::string_view catalog_id,
                                             bool allow_nested)
{
    auto scheme = property(exchange, "partitioningScheme");
    const auto layout = scan_symbols(scheme, "outputLayout");
    if (keys.empty() && yyjson_arr_size(array_field(exchange, "sources")) == 1) {
        const auto channels = only_element(exchange, "inputs");
        const auto partition = property(scheme, "partitioning");
        const auto system = property(property(partition, "handle"), "connectorHandle");
        if (string_field(exchange, "scope") != "LOCAL" || string_field(exchange, "type") != "GATHER" ||
            string_field(system, "function") != "SINGLE" || present(exchange, "orderingScheme") ||
            !output_buckets(scheme).empty() || !yyjson_is_arr(channels) || yyjson_arr_size(channels) != layout.size()) {
            throw std::invalid_argument("Expected an unordered local GATHER over Trino FINAL exchange");
        }
        for (std::size_t index = 0; index < layout.size(); ++index) {
            if (!(read_symbol(yyjson_arr_get(channels, index)) == layout[index])) {
                throw std::invalid_argument("Trino FINAL exchange GATHER changes output channels");
            }
        }
        exchange = only_element(exchange, "sources");
        scheme = property(exchange, "partitioningScheme");
        if (scan_symbols(scheme, "outputLayout") != layout) {
            throw std::invalid_argument("Trino FINAL exchange differs from its GATHER output");
        }
    }
    const auto partitioning = property(scheme, "partitioning");
    const auto system = property(property(partitioning, "handle"), "connectorHandle");
    const auto distribution = keys.empty() ? "GATHER" : "REPARTITION";
    const auto round_robin = keys.empty() && string_field(exchange, "type") == "REPARTITION" &&
        string_field(system, "function") == "ROUND_ROBIN";
    const auto sources = array_field(exchange, "sources");
    const auto inputs = array_field(exchange, "inputs");
    const auto count = yyjson_arr_size(sources);
    if (string_field(exchange, "@type") != "exchange" || string_field(exchange, "scope") != "LOCAL" ||
        (!round_robin && (string_field(exchange, "type") != distribution ||
                         string_field(system, "function") != (keys.empty() ? "SINGLE" : "HASH"))) ||
        present(exchange, "orderingScheme") || !output_buckets(scheme).empty() ||
        count < 2 || count > max_output_partitions || yyjson_arr_size(inputs) != count ||
        yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
        throw std::invalid_argument("Unsupported multi-input Trino local exchange");
    }
    if (!keys.empty()) {
        std::vector<std::size_t> expected;
        for (const auto key : keys) expected.push_back(numeric_channel(layout, key));
        const auto actual = hash_channels(partitioning, layout);
        if (actual.size() != expected.size() || !std::is_permutation(actual.begin(), actual.end(), expected.begin())) {
            throw std::invalid_argument("Trino local exchange does not hash on the partition keys");
        }
    }

    std::unordered_set<std::string> nodes;
    std::unordered_set<std::string> fragments;
    for (std::size_t index = 0; index < count; ++index) {
        auto source = yyjson_arr_get(sources, index);
        yyjson_val* assignments = nullptr;
        if (string_field(source, "@type") == "project") {
            assignments = property(property(source, "assignments"), "assignments");
            source = property(source, "source");
        }
        const auto channels = yyjson_arr_get(inputs, index);
        if (!yyjson_is_arr(channels) || yyjson_arr_size(channels) != layout.size()) {
            throw std::invalid_argument("Trino exchange input width differs from its output");
        }
        std::vector<ScanSymbol> references;
        for (std::size_t channel = 0; channel < layout.size(); ++channel) {
            auto symbol = read_symbol(yyjson_arr_get(channels, channel));
            if (assignments) {
                const auto reference = property(assignments, symbol_key(symbol).c_str());
                if (string_field(reference, "@type") != "reference" || string_field(reference, "type") != symbol.type) {
                    throw std::invalid_argument("Trino exchange requires a type-preserving input projection");
                }
                symbol = read_symbol(reference);
            }
            if (symbol.type != layout[channel].type) {
                throw std::invalid_argument("Trino exchange input type differs from its output");
            }
            references.push_back(symbol);
        }
        GroupedRemoteInput binding;
        if (string_field(source, "@type") == "remoteSource" &&
            string_field(source, "exchangeType") == distribution && !present(source, "orderingScheme")) {
            auto remote = remote_projection(source, references);
            binding.node = string_field(source, "id");
            binding.fragments = std::move(remote->fragments);
            binding.projection = {std::move(remote->layout), std::move(remote->output_channels)};
        } else if (allow_nested && keys.empty() && string_field(source, "@type") == "aggregation" &&
                   string_field(source, "step") == "PARTIAL" &&
                   string_field(property(source, "source"), "@type") == "aggregation") {
            auto branch = decode_grouped_aggregation(root, source, references, catalog_id, true, false, true);
            if (!branch || branch->remote_fragment.empty() || !branch->upstream_aggregation ||
                !branch->grouped_aggregation || !branch->upstream_aggregation->keys.empty() ||
                !branch->grouped_aggregation->keys.empty()) {
                throw std::invalid_argument("Expected a global FINAL and PARTIAL in the Trino exchange branch");
            }
            binding.node = std::move(branch->source);
            binding.fragments.push_back(std::move(branch->remote_fragment));
            binding.aggregation.emplace(GroupedRemoteInput::LocalAggregation{
                std::move(*branch->upstream_aggregation), std::move(*branch->grouped_aggregation)});
        } else {
            throw std::invalid_argument("Unsupported Trino local exchange branch");
        }
        if (binding.node.empty() || binding.node.find_first_not_of("0123456789") != std::string::npos ||
            !nodes.insert(binding.node).second) {
            throw std::invalid_argument("Invalid or repeated Trino exchange source node");
        }
        for (const auto& fragment : binding.fragments) {
            if (fragment.empty() || fragment.find_first_not_of("0123456789") != std::string::npos ||
                !fragments.insert(fragment).second) {
                throw std::invalid_argument("Repeated producer fragment in a Trino local exchange");
            }
        }
        plan.grouped_remote_inputs.push_back(std::move(binding));
    }
    return layout;
}

// 按 groupingSets 的声明顺序收集分组键，再按 aggregations 对象顺序收集聚合输出。
// partial 只影响聚合签名和输出类型选择，不改变输出符号名称；返回的 string_view 借用当前 JSON。
std::vector<ScanSymbol> aggregate_outputs(yyjson_val* node, bool partial)
{
    auto outputs = scan_symbols(property(node, "groupingSets"), "groupingKeys", true);
    const auto entries = property(node, "aggregations");
    yyjson_obj_iter iterator = yyjson_obj_iter_with(entries);
    while (const auto key = yyjson_obj_iter_next(&iterator)) {
        const auto call = aggregate_call(yyjson_obj_iter_get_val(key), partial);
        outputs.push_back(aggregate_symbol(key, aggregate_output_type(call, partial)));
    }
    return outputs;
}

// 将 Trino AggregationNode 绑定为 DuckDB 分组聚合计划。
//
// 返回 nullopt 表示节点属于另一条旧布局或调用方应先尝试其他解码器；一旦识别为当前分组聚合
// 合同但字段、类型、递归子节点或输出投影不满足要求，就抛出 invalid_argument/
// UnsupportedFragment，避免把不完整计划带入执行。root/node 仅在调用期间借用，返回的计划持有
// 独立字符串、表达式和投影。force_grouped 会关闭旧单键 SUM 快速路径；allow_nested 控制是否
// 允许递归绑定 PARTIAL/FINAL 聚合，递归过程中移动内层 plan 到当前 plan。
std::optional<BigintScanPlan> decode_grouped_aggregation(yyjson_val* root, yyjson_val* node,
                                                        const std::vector<ScanSymbol>& outputs, std::string_view catalog_id,
                                                        bool allow_nested, bool scan_only, bool force_grouped)
{
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    yyjson_val* project = nullptr;
    yyjson_val* output_exchange = nullptr;
    yyjson_val* output_filter = nullptr;
    const auto wrapper = node;
    if (string_field(wrapper, "@type") == "project" || string_field(wrapper, "@type") == "filter") {
        auto source = wrapper;
        if (string_field(source, "@type") == "project") {
            project = property(property(source, "assignments"), "assignments");
            source = property(source, "source");
        }
        if (string_field(source, "@type") == "filter") {
            output_filter = property(source, "predicate");
            source = property(source, "source");
        }
        if (string_field(source, "@type") == "exchange") {
            const auto children = array_field(source, "sources");
            if (yyjson_arr_size(children) == 1 &&
                string_field(yyjson_arr_get_first(children), "@type") == "aggregation") {
                output_exchange = source;
                source = yyjson_arr_get_first(children);
            }
        }
        if (string_field(source, "@type") != "aggregation") {
            return std::nullopt;
        }
        node = source;
    }
    if (string_field(node, "@type") != "aggregation") return std::nullopt;
    const auto entries = property(node, "aggregations");
    const auto grouping = property(node, "groupingSets");
    const auto group_count = yyjson_arr_size(array_field(grouping, "groupingKeys"));
    if (!yyjson_is_obj(entries) || (yyjson_obj_size(entries) == 0 && group_count == 0)) {
        return std::nullopt;
    }
    const auto step = string_field(node, "step");
    const bool partial = step == "PARTIAL";
    const bool single = step == "SINGLE";
    const bool intermediate_only = step == "INTERMEDIATE";
    const bool raw_input = partial || single || (intermediate_only && yyjson_obj_size(entries) == 0);
    auto source = property(node, "source");
    bool multi_exchange = false;
    if (step == "FINAL" && !scan_only && string_field(source, "@type") == "exchange") {
        const auto children = array_field(source, "sources");
        const auto first = yyjson_arr_get_first(children);
        multi_exchange = yyjson_arr_size(children) > 1 ||
            (group_count == 0 && yyjson_arr_size(children) == 1 && string_field(first, "@type") == "exchange" &&
             yyjson_arr_size(array_field(first, "sources")) > 1);
    }
    if (!force_grouped && !multi_exchange && yyjson_obj_size(entries) == 0 && group_count == 1 &&
        outputs.size() == 1 && outputs.front().type == "bigint" &&
        !project && !output_filter && !output_exchange) {
        const auto wire = property(root, "outputPartitioningScheme");
        const auto output = property(property(property(wire, "partitioning"), "handle"), "connectorHandle");
        auto input = source;
        if (string_field(input, "@type") == "project") input = property(input, "source");
        if (string_field(input, "@type") == "filter") input = property(input, "source");
        // 保留原来的单键扫描和汇聚路径。
        if ((partial && string_field(input, "@type") == "tableScan") ||
            (step == "FINAL" && string_field(output, "function") == "SINGLE")) {
            return std::nullopt;
        }
    }
    const bool legacy_bigint_layout = outputs.size() == group_count + 1 &&
        std::all_of(outputs.begin(), outputs.end(), [](const auto& output) { return output.type == "bigint"; }) &&
        (group_count == 0 || (group_count == 1 &&
            string_field(yyjson_arr_get_first(array_field(grouping, "groupingKeys")), "type") == "bigint"));
    if (!force_grouped && !single && !multi_exchange && legacy_bigint_layout && yyjson_obj_size(entries) == 1 &&
        !project && !output_filter && !output_exchange) {
        yyjson_obj_iter iterator = yyjson_obj_iter_with(entries);
        const auto entry = yyjson_obj_iter_get_val(yyjson_obj_iter_next(&iterator));
        if (string_field(property(entry, "resolvedFunction"), "functionId") == "sum(bigint):bigint") return std::nullopt;
    }
    const auto keys = scan_symbols(grouping, "groupingKeys", true);
    const auto globals = array_field(grouping, "globalGroupingSets");
    const auto pre_grouped = scan_symbols(node, "preGroupedSymbols", true);
    // Run156 的 SINGLE 流式聚合会在 preGroupedSymbols 中按不同顺序回传全部分组键。
    // 键集合相同即说明输入已经按完整分组键预分组；执行仍按本次绑定的键通道聚合。
    const bool pre_grouped_all_keys = !pre_grouped.empty() && pre_grouped.size() == keys.size() &&
        std::is_permutation(pre_grouped.begin(), pre_grouped.end(), keys.begin());
    const bool valid_globals = keys.empty() ? yyjson_arr_size(globals) == 1 &&
        yyjson_is_uint(yyjson_arr_get_first(globals)) && yyjson_get_uint(yyjson_arr_get_first(globals)) == 0
        : yyjson_arr_size(globals) == 0;
    if ((!raw_input && step != "FINAL") || uint_field(grouping, "groupingSetCount") != 1 ||
        !valid_globals ||
        (!pre_grouped.empty() && !pre_grouped_all_keys) || present(node, "groupIdSymbol") ||
        (partial && (project || output_filter || output_exchange)) ||
        keys.size() + yyjson_obj_size(entries) > max_bigint_channels) {
        throw std::invalid_argument("Unsupported Trino grouped aggregation layout or step");
    }

    BigintScanPlan plan;
    GroupedAggregationPlan grouped{};
    grouped.partial = partial || intermediate_only;
    // SINGLE 可能是 Values 上的常量聚合，也可能是 Join 输出上的单阶段原始输入聚合。
    // 后者仍按原始行输入绑定，不能把参数误当成已经生成的聚合状态。
    grouped.raw_input = single;
    std::array<ProjectionScope, 4> projection_scopes{};
    std::size_t projection_count = 0;
    std::vector<ScanSymbol> inputs;
    if (single && string_field(source, "@type") == "values") {
        inputs = scan_symbols(source, "outputSymbols");
        const auto values = array_field(source, "rows");
        const auto count = uint_field(source, "rowCount");
        if (count != yyjson_arr_size(values) || count > 1024) {
            throw std::invalid_argument("Unsupported Trino Values row count");
        }
        for (std::size_t index = 0; index < count; ++index) {
            const auto entry = yyjson_arr_get(values, index);
            const auto items = array_field(entry, "items");
            if (string_field(entry, "@type") != "row" || yyjson_arr_size(items) != inputs.size()) {
                throw std::invalid_argument("Unsupported Trino Values row layout");
            }
            std::vector<ExpressionConstant> row;
            for (std::size_t channel = 0; channel < inputs.size(); ++channel) {
                const auto item = yyjson_arr_get(items, channel);
                if (string_field(item, "@type") != "constant") {
                    throw std::invalid_argument("Expected a constant Trino Values item");
                }
                row.push_back(decode_expression(item, inputs[channel].type, {}).constant);
            }
            plan.constant_rows.push_back(std::move(row));
        }
    } else if (raw_input) {
        const auto read_projections = [&] {
            while (string_field(source, "@type") == "project") {
                if (projection_count == projection_scopes.size()) {
                    throw std::invalid_argument("Trino aggregate input projection exceeds the depth limit");
                }
                auto& scope = projection_scopes[projection_count];
                scope.assignments = property(property(source, "assignments"), "assignments");
                if (projection_count != 0) {
                    projection_scopes[projection_count - 1].source = &scope;
                }
                ++projection_count;
                source = property(source, "source");
            }
        };
        read_projections();
        const auto before_filter = projection_count;
        yyjson_val* predicate = nullptr;
        if (string_field(source, "@type") == "filter") {
            predicate = property(source, "predicate");
            source = property(source, "source");
            read_projections();
        }
        const auto input_type = string_field(source, "@type");
        if (single && input_type != "join" && input_type != "semiJoin") {
            throw std::invalid_argument("Expected a Join or constant Values input for SINGLE aggregation");
        }
        if (input_type == "join" && !scan_only) {
            inputs = join_outputs(source);
            bind_join(plan, root, source, inputs, catalog_id);
        } else if (input_type == "semiJoin" && !scan_only) {
            inputs = bind_null_aware_anti_join(plan, root, source, predicate, catalog_id);
            predicate = nullptr;
        } else if (input_type == "aggregation" && allow_nested &&
                   (string_field(source, "step") == "FINAL" || string_field(source, "step") == "SINGLE")) {
            const bool nested_single = string_field(source, "step") == "SINGLE";
            inputs = aggregate_outputs(source, false);
            auto inner = decode_grouped_aggregation(root, source, inputs, catalog_id, false, false, force_grouped);
            if (!inner || (!inner->grouped_aggregation) || (inner->remote_fragment.empty() && inner->joins.empty())) {
                throw std::invalid_argument("Expected a grouped FINAL or SINGLE below PARTIAL aggregation");
            }
            plan = std::move(*inner);
            if (nested_single && !plan.joins.empty()) {
                // SINGLE 是 Join 之后的单阶段原始布尔聚合，没有 PARTIAL/INTERMEDIATE 状态层。
                plan.finalize_local_aggregation = std::move(plan.grouped_aggregation);
            } else if (plan.joins.empty()) {
                plan.upstream_aggregation = std::move(plan.grouped_aggregation);
            } else {
                if (!plan.intermediate_aggregation) {
                    throw std::invalid_argument("Missing local partial aggregation below Trino FINAL");
                }
                plan.finalize_local_aggregation = std::move(plan.grouped_aggregation);
            }
            plan.grouped_aggregation.reset();
        } else if (single) {
            // 上面的 Join/SemiJoin 分支已经绑定输入；其他节点必须继续 fail closed。
            throw std::invalid_argument("Expected a Join input for raw SINGLE aggregation");
        } else {
            inputs = bind_aggregate_scan(plan, root, source, catalog_id);
            const auto handle = read_only_iceberg_handle(source, catalog_id);
            const auto constraints = array_field(property(handle, "unenforcedPredicate"), "columnDomains");
            for (std::size_t index = 0; index < yyjson_arr_size(constraints); ++index) {
                grouped.constraints.push_back(decode_scan_domain(yyjson_arr_get(constraints, index), plan.columns, inputs));
            }
        }
        if (predicate) {
            const auto* scope = before_filter < projection_count ? &projection_scopes[before_filter] : nullptr;
            grouped.filter = decode_expression(predicate, "boolean", inputs, 0, scope);
        }
    } else if (multi_exchange) {
        inputs = bind_multi_source_exchange(plan, root, source, keys, catalog_id, allow_nested);
    } else {
        auto exchange = source;
        if (string_field(source, "@type") == "exchange") source = only_element(source, "sources");
        const auto distribution = keys.empty() ? "GATHER" : "REPARTITION";
        const bool local_partial = string_field(source, "@type") == "aggregation" &&
            string_field(source, "step") == "PARTIAL" && exchange != source;
        if (string_field(source, "@type") == "join" && !scan_only) {
            inputs = exchange == source ? join_outputs(source) :
                join_exchange_layout(exchange, keys);
            bind_join(plan, root, source, inputs, catalog_id);
        } else if (local_partial) {
            inputs = scan_symbols(property(exchange, "partitioningScheme"), "outputLayout");
            auto input = decode_grouped_aggregation(root, source, inputs, catalog_id, false, false, true);
            if (!input || input->joins.empty() || input->intermediate_aggregation || !input->grouped_aggregation) {
                throw std::invalid_argument("Unsupported local PARTIAL under grouped FINAL");
            }
            plan = std::move(*input);
            plan.intermediate_aggregation = std::move(plan.grouped_aggregation);
        } else {
            if (string_field(source, "@type") != "remoteSource" || string_field(source, "exchangeType") != distribution ||
                string_field(source, "retryPolicy") != "NONE" || present(source, "orderingScheme") ||
                yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
                throw std::invalid_argument("Expected a partitioned RemoteSource for grouped FINAL");
            }
            inputs = scan_symbols(source, "outputs");
            plan.source = string_field(source, "id");
            plan.remote_fragment = value_string(only_element(source, "sourceFragmentIds"), "sourceFragmentIds");
        }
        if (exchange != source) {
            const auto layout = property(exchange, "partitioningScheme");
            const auto channels = only_element(exchange, "inputs");
            if (string_field(exchange, "scope") != "LOCAL" || string_field(exchange, "type") != distribution ||
                present(exchange, "orderingScheme") || scan_symbols(layout, "outputLayout") != inputs ||
                yyjson_arr_size(channels) != inputs.size()) {
                throw std::invalid_argument("Expected an identity grouped local exchange");
            }
            for (std::size_t index = 0; index < inputs.size(); ++index) {
                if (!(read_symbol(yyjson_arr_get(channels, index)) == inputs[index])) {
                    throw std::invalid_argument("Grouped local exchange changes output channels");
                }
            }
        }
    }
    for (const auto input : inputs) grouped.input_layout.push_back(block_type(input.type));
    for (const auto key : keys) {
        std::optional<ScalarExpression> computed;
        if (projection_count != 0) {
            const auto& scope = projection_scopes.front();
            const auto expression = property(scope.assignments, symbol_key(key).c_str());
            auto bound = decode_expression(expression, key.type, inputs, 0, scope.source);
            if (bound.operation == ScalarExpression::Op::input &&
                block_type(inputs[bound.channel].type) == block_type(key.type)) {
                grouped.key_channels.push_back(bound.channel);
            } else {
                computed = std::move(bound);
                grouped.key_channels.push_back(0);
            }
        } else {
            grouped.key_channels.push_back(numeric_channel(inputs, key));
        }
        grouped.keys.push_back(block_type(key.type));
        grouped.key_expressions.push_back(std::move(computed));
    }
    std::vector<ScanSymbol> intermediate = keys;
    yyjson_obj_iter iterator = yyjson_obj_iter_with(entries);
    while (const auto key = yyjson_obj_iter_next(&iterator)) {
        const auto entry = yyjson_obj_iter_get_val(key);
        const auto call = aggregate_call(entry, raw_input);
        const auto state = aggregate_output_type(call, true);
        intermediate.push_back(aggregate_symbol(key, aggregate_output_type(call, partial)));
        GroupedAggregationPlan::Aggregate aggregate{call.kind, {}, 0, block_type(call.result_type)};
        if (call.kind == Kind::sum_decimal || call.kind == Kind::avg_decimal) {
            aggregate.precision = scan_type(call.result_type).precision;
            aggregate.short_decimal_input = raw_input && block_type(call.input_type) == BlockType::long_array;
        }
        if (call.argument) {
            const auto argument = read_symbol(call.argument);
            if (argument.type != (raw_input ? call.input_type : state)) {
                throw std::invalid_argument("Trino aggregate input differs from its declared type");
            }
            if (partial && projection_count != 0) {
                aggregate.input = decode_expression(call.argument, argument.type, inputs, 0, &projection_scopes.front());
            } else {
                aggregate.input = ScalarExpression{ScalarExpression::Op::input, numeric_channel(inputs, argument)};
            }
        }
        grouped.aggregates.push_back(std::move(aggregate));
    }
    if (output_exchange) {
        const auto scheme = property(output_exchange, "partitioningScheme");
        const auto partitioning = property(scheme, "partitioning");
        const auto system = property(property(partitioning, "handle"), "connectorHandle");
        const auto layout = scan_symbols(scheme, "outputLayout");
        const auto channels = only_element(output_exchange, "inputs");
        if (string_field(output_exchange, "scope") != "LOCAL" ||
            string_field(output_exchange, "type") != "REPARTITION" ||
            string_field(system, "function") != "ROUND_ROBIN" ||
            present(output_exchange, "orderingScheme") || !output_buckets(scheme).empty() ||
            !yyjson_is_arr(channels) || yyjson_arr_size(channels) != layout.size() ||
            layout.size() != intermediate.size() || !std::is_permutation(layout.begin(), layout.end(), intermediate.begin())) {
            throw std::invalid_argument("Expected an unordered local ROUND_ROBIN after aggregation");
        }
        for (std::size_t index = 0; index < layout.size(); ++index) {
            if (!(layout[index] == read_symbol(yyjson_arr_get(channels, index)))) {
                throw std::invalid_argument("Trino local aggregate output exchange changes channels");
            }
        }
    }
    if (output_filter) {
        grouped.output_filter = decode_expression(output_filter, "boolean", intermediate);
    }
    for (const auto output : outputs) {
        GroupedAggregationPlan::Output binding{block_type(output.type), 0, {}};
        const auto expression = project ? property(project, symbol_key(output).c_str()) : nullptr;
        if (expression && string_field(expression, "@type") != "reference") {
            binding.expression = decode_expression(expression, output.type, intermediate);
        } else {
            const auto symbol = expression ? read_symbol(expression) : output;
            if (symbol.type != output.type) throw std::invalid_argument("Trino aggregate output changes type");
            binding.channel = numeric_channel(intermediate, symbol);
        }
        grouped.outputs.push_back(std::move(binding));
    }
    plan.grouped_aggregation = std::move(grouped);
    return plan;
}

// 识别全局无过滤 DECIMAL SUM 的 PARTIAL/FINAL 专用状态链。返回 nullopt 表示应交给其他聚合解码器；
// 一旦 functionId、阶段、RemoteSource 或精度匹配但布局不合法，就抛出绑定错误，避免静默走普通聚合。
std::optional<BigintScanPlan> decode_decimal_sum(yyjson_val* root, yyjson_val* node, ScanSymbol output,
                                                std::string_view catalog_id)
{
    if (string_field(node, "@type") != "aggregation") return std::nullopt;
    const auto aggregations = property(node, "aggregations");
    const auto entry = yyjson_obj_get(aggregations, symbol_key(output).c_str());
    if (yyjson_obj_size(aggregations) != 1 || !entry) return std::nullopt;
    const auto function = property(entry, "resolvedFunction");
    if (string_field(function, "functionId") != decimal_sum_id) return std::nullopt;
    const auto signature = property(function, "signature");
    const auto input_type = value_string(only_element(signature, "argumentTypes"), "argumentTypes");
    const auto input = scan_type(input_type);
    const auto expected = "decimal(38," + std::to_string(input.scale) + ")";
    const auto argument = only_element(entry, "arguments");
    const auto input_symbol = read_symbol(argument);
    const auto grouping = property(node, "groupingSets");
    const auto globals = array_field(grouping, "globalGroupingSets");
    const auto global = yyjson_arr_get_first(globals);
    if (input.type != iceberg::ColumnType::decimal || string_field(function, "catalogHandle") != "system:normal:system" ||
        string_field(function, "functionKind") != "AGGREGATE" || string_field(signature, "returnType") != expected ||
        !yyjson_is_false(property(entry, "distinct")) || present(entry, "filter") || present(entry, "mask") ||
        present(entry, "orderingScheme") || string_field(argument, "@type") != "reference" ||
        yyjson_arr_size(globals) != 1 || !yyjson_is_uint(global) || yyjson_get_uint(global) != 0 ||
        uint_field(grouping, "groupingSetCount") != 1 || yyjson_arr_size(array_field(grouping, "groupingKeys")) != 0 ||
        yyjson_arr_size(array_field(node, "preGroupedSymbols")) != 0 || present(node, "groupIdSymbol")) {
        throw std::invalid_argument("Expected a global unfiltered Trino DECIMAL SUM");
    }
    auto source = property(node, "source");
    const auto step = string_field(node, "step");
    BigintScanPlan plan;
    if (step == "FINAL") {
        if (string_field(source, "@type") == "exchange") {
            const auto scheme = property(source, "partitioningScheme");
            const auto inputs = only_element(source, "inputs");
            const auto handle = property(property(property(scheme, "partitioning"), "handle"), "connectorHandle");
            if (string_field(source, "scope") != "LOCAL" || string_field(source, "type") != "GATHER" ||
                present(source, "orderingScheme") || scan_symbols(scheme, "outputLayout") != std::vector<ScanSymbol>{input_symbol} ||
                yyjson_arr_size(inputs) != 1 || !(read_symbol(yyjson_arr_get_first(inputs)) == input_symbol) ||
                string_field(handle, "function") != "SINGLE" ||
                !output_buckets(scheme).empty()) {
                throw std::invalid_argument("Expected an identity local GATHER for DECIMAL SUM");
            }
            source = only_element(source, "sources");
        }
        if (output.type != expected || input_symbol.type != "varbinary" || string_field(source, "@type") != "remoteSource" ||
            string_field(source, "exchangeType") != "GATHER" || string_field(source, "retryPolicy") != "NONE" ||
            present(source, "orderingScheme") || scan_symbols(source, "outputs") != std::vector<ScanSymbol>{input_symbol} ||
            yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
            throw std::invalid_argument("Expected one GATHER RemoteSource carrying DECIMAL SUM state");
        }
        plan.operation = BigintScanPlan::Operation::final_decimal_sum;
        plan.remote_fragment = value_string(only_element(source, "sourceFragmentIds"), "sourceFragmentIds");
    } else if (step == "PARTIAL") {
        if (output.type != "varbinary" || input_symbol.type != input_type) {
            throw std::invalid_argument("Invalid DECIMAL SUM partial input or output type");
        }
        yyjson_val* expression = argument;
        if (string_field(source, "@type") == "project") {
            const auto assignments = property(property(source, "assignments"), "assignments");
            expression = property(assignments, symbol_key(input_symbol).c_str());
            source = property(source, "source");
        }
        yyjson_val* predicate = nullptr;
        if (string_field(source, "@type") == "filter") {
            predicate = property(source, "predicate");
            source = property(source, "source");
        }
        const auto inputs = bind_aggregate_scan(plan, root, source, catalog_id);
        const auto handle = read_only_iceberg_handle(source, catalog_id);
        DecimalPartialPlan partial{decode_expression(expression, input_type, inputs), {}, {}};
        if (predicate) partial.filter = decode_expression(predicate, "boolean", inputs);
        const auto constraints = array_field(property(handle, "unenforcedPredicate"), "columnDomains");
        for (std::size_t index = 0; index < yyjson_arr_size(constraints); ++index) {
            partial.constraints.push_back(decode_scan_domain(yyjson_arr_get(constraints, index), plan.columns, inputs));
        }
        plan.operation = BigintScanPlan::Operation::partial_decimal_sum;
        plan.decimal_partial = std::move(partial);
    } else {
        throw std::invalid_argument("Expected a PARTIAL or FINAL Trino DECIMAL SUM");
    }
    plan.source = string_field(source, "id");
    return plan;
}

// 绑定历史 BIGINT 聚合链，支持全局 SUM、单键分组 SUM 和单键 DISTINCT。scan 是可推进的借用语义节点；
// 成功时把 scan 移到 source，并通过 operation/output 告知调用方应使用 PARTIAL/FINAL 哪条执行路径。
std::optional<BigintScanPlan> bind_bigint_aggregation(yyjson_val* root, yyjson_val*& scan,
                                                     std::vector<std::string_view>& output,
                                                     BigintScanPlan::Operation& operation,
                                                     const std::vector<std::uint32_t>& buckets,
                                                     std::size_t hash_channel, bool typed_projection)
{
    auto column = output.front();
    if (string_field(scan, "@type") != "aggregation") {
        return std::nullopt;
    }
    if (typed_projection) {
        throw std::invalid_argument("Unsupported typed Trino aggregation");
    }
    if (hash_channel != 0) {
        throw std::invalid_argument("Expected the aggregation hash key in the first channel");
    }
    const auto aggregations = property(scan, "aggregations");
    const bool distinct = yyjson_is_obj(aggregations) && yyjson_obj_size(aggregations) == 0;
    const bool grouped_sum = !distinct && output.size() == 2;
    if (output.size() != 1 && !grouped_sum) {
        throw std::invalid_argument("Expected one BIGINT output or one BIGINT grouping key and result");
    }
    if (distinct) {
        require_distinct(scan, column);
    } else if (grouped_sum) {
        const auto grouping = property(scan, "groupingSets");
        if (bigint_symbol(only_element(grouping, "groupingKeys")) != column) {
            throw std::invalid_argument("Expected the BIGINT grouping key in the first output channel");
        }
        output = {column, sum_input(scan, output[1], true)};
    } else {
        column = sum_input(scan, column, false);
        output = {column};
    }
    const auto step = string_field(scan, "step");
    scan = property(scan, "source");
    if (step == "PARTIAL") {
        operation = distinct ? BigintScanPlan::Operation::partial_distinct :
                    grouped_sum ? BigintScanPlan::Operation::partial_group_sum : BigintScanPlan::Operation::partial_sum;
    } else if (step == "FINAL") {
        const auto exchange = distinct || grouped_sum ? "REPARTITION" : "GATHER";
        if (string_field(scan, "@type") == "exchange") {
            const auto inputs = only_element(scan, "inputs");
            const auto partition = property(scan, "partitioningScheme");
            if (string_field(scan, "scope") != "LOCAL" || string_field(scan, "type") != exchange ||
                bigint_symbols(partition, "outputLayout") != output ||
                yyjson_arr_size(inputs) != output.size() ||
                present(scan, "orderingScheme")) {
                throw std::invalid_argument("Expected identity single-source local exchange");
            }
            for (std::size_t channel = 0; channel < output.size(); ++channel) {
                if (bigint_symbol(yyjson_arr_get(inputs, channel)) != output[channel]) {
                    throw std::invalid_argument("Expected identity local exchange channel mapping");
                }
            }
            output_buckets(partition);
            const auto local_partitioning = property(partition, "partitioning");
            const auto local_handle = property(property(local_partitioning, "handle"), "connectorHandle");
            if (distinct || grouped_sum) {
                if (string_field(local_handle, "function") != "HASH" ||
                    hash_channels(local_partitioning, scan_symbols(partition, "outputLayout")) !=
                        std::vector<std::size_t>{0}) {
                    throw std::invalid_argument("Expected local exchange to hash the grouping key");
                }
            } else if (string_field(local_handle, "function") != "SINGLE") {
                throw std::invalid_argument("Expected local exchange to gather a global sum");
            }
            scan = only_element(scan, "sources");
        }
        if (!buckets.empty() || string_field(scan, "@type") != "remoteSource" || string_field(scan, "exchangeType") != exchange ||
            string_field(scan, "retryPolicy") != "NONE" || present(scan, "orderingScheme") ||
            bigint_symbols(scan, "outputs") != output ||
            yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
            throw std::invalid_argument("Expected a single unsorted RemoteSource for final aggregation");
        }
        return BigintScanPlan{std::string(string_field(scan, "id")), {},
                distinct ? BigintScanPlan::Operation::final_distinct :
                grouped_sum ? BigintScanPlan::Operation::final_group_sum : BigintScanPlan::Operation::final_sum,
                std::string(value_string(only_element(scan, "sourceFragmentIds"), "sourceFragmentIds")), {}, {}};
    } else {
        throw std::invalid_argument("Expected PARTIAL or FINAL BIGINT sum");
    }
    return std::nullopt;
}

}
