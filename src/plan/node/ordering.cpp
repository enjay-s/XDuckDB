// 输出分区桶映射、HASH 通道、排序键以及 TopN/Limit/RemoteProjection 绑定。

#include "plan/node/binding.hpp"

#include "plan/type/mapping.hpp"

namespace xduckdb::plan::detail {

// 解析并校验 outputPartitioningScheme 的桶映射，SINGLE/BROADCAST 可返回空映射。
std::vector<std::uint32_t> output_buckets(yyjson_val* scheme)
{
    const auto partitioning = property(scheme, "partitioning");
    const auto handle = property(partitioning, "handle");
    const auto system = property(handle, "connectorHandle");
    const auto buckets = yyjson_obj_get(scheme, "bucketToPartition");
    if (present(handle, "catalogHandle") || !yyjson_is_false(property(handle, "scaleWriters")) ||
        !yyjson_is_false(property(scheme, "replicateNullsAndAny"))) {
        throw std::invalid_argument("Unsupported Trino partitioning contract");
    }
    if (string_field(system, "partitioning") == "SINGLE" && string_field(system, "function") == "SINGLE" &&
        yyjson_arr_size(array_field(partitioning, "arguments")) == 0 &&
        (!present(scheme, "bucketToPartition") ||
         (yyjson_arr_size(buckets) == 1 && yyjson_is_uint(yyjson_arr_get_first(buckets)) &&
          yyjson_get_uint(yyjson_arr_get_first(buckets)) == 0))) {
        return {};
    }
    const auto function = string_field(system, "function");
    if (string_field(system, "partitioning") == "FIXED" && function == "BROADCAST" &&
        yyjson_arr_size(array_field(partitioning, "arguments")) == 0) {
        return {};
    }
    const bool round_robin = function == "ROUND_ROBIN" &&
        yyjson_arr_size(array_field(partitioning, "arguments")) == 0;
    if (string_field(system, "partitioning") != "FIXED" || (function != "HASH" && !round_robin)) {
        throw std::invalid_argument("Expected SINGLE, HASH or ROUND_ROBIN Trino output");
    }
    if (present(scheme, "bucketToPartition") &&
        (!yyjson_is_arr(buckets) || yyjson_arr_size(buckets) == 0 || yyjson_arr_size(buckets) > 4096)) {
        throw std::invalid_argument("Unsupported Trino HASH bucket mapping");
    }
    std::vector<std::uint32_t> mapping;
    size_t index, count;
    yyjson_val* value;
    yyjson_arr_foreach(buckets, index, count, value) {
        if (!yyjson_is_uint(value) || yyjson_get_uint(value) >= max_output_partitions) {
            throw std::invalid_argument("Invalid Trino bucket output partition");
        }
        mapping.push_back(yyjson_get_uint(value));
    }
    return mapping;
}

// 将 HASH partitioning arguments 绑定到输出布局中的唯一通道。
std::vector<std::size_t> hash_channels(yyjson_val* partitioning, const std::vector<ScanSymbol>& layout)
{
    const auto arguments = array_field(partitioning, "arguments");
    const auto size = yyjson_arr_size(arguments);
    if (size == 0 || size > max_bigint_channels) {
        throw std::invalid_argument("Unsupported Trino HASH key count");
    }
    std::vector<std::size_t> channels;
    channels.reserve(size);
    for (std::size_t index = 0; index < size; ++index) {
        const auto expression = property(yyjson_arr_get(arguments, index), "expression");
        if (string_field(expression, "@type") != "reference") {
            throw std::invalid_argument("Trino HASH argument must be a bound symbol");
        }
        channels.push_back(numeric_channel(layout, read_symbol(expression)));
    }
    return channels;
}

// 绑定排序符号、方向和 NULL 顺序，并拒绝重复排序通道。
std::vector<SortKey> sort_keys(yyjson_val* node, const std::vector<ScanSymbol>& layout)
{
    const auto scheme = property(node, "orderingScheme");
    const auto symbols = scan_symbols(scheme, "orderBy");
    const auto orderings = property(scheme, "orderings");
    if (!yyjson_is_obj(orderings) || yyjson_obj_size(orderings) != symbols.size()) {
        throw std::invalid_argument("Trino ordering symbols and directions differ");
    }
    std::vector<SortKey> keys;
    for (const auto symbol : symbols) {
        const auto order = string_field(orderings, symbol_key(symbol).c_str());
        if (order != "ASC_NULLS_FIRST" && order != "ASC_NULLS_LAST" &&
            order != "DESC_NULLS_FIRST" && order != "DESC_NULLS_LAST") {
            throw std::invalid_argument("Unsupported Trino sort order");
        }
        const auto channel = numeric_channel(layout, symbol);
        if (std::any_of(keys.begin(), keys.end(), [&](const auto& key) { return key.channel == channel; })) {
            throw std::invalid_argument("Duplicate Trino sort key");
        }
        keys.push_back({channel, order.substr(0, 4) == "DESC", order.find("FIRST") != std::string_view::npos});
    }
    return keys;
}

// 识别 Sort/Gather/TopN 投影链，提取可由远端或本地排序执行的模式。
std::optional<RemoteProjectionPlan> remote_projection(yyjson_val*& node, const std::vector<ScanSymbol>& layout)
{
    using Mode = RemoteProjectionPlan::Mode;
    auto source = node;
    yyjson_val* gather = nullptr;
    if (string_field(source, "@type") == "exchange") {
        const auto children = array_field(source, "sources");
        if (yyjson_arr_size(children) != 1 ||
            string_field(yyjson_arr_get_first(children), "@type") != "sort") {
            return std::nullopt;
        }
        gather = source;
        source = yyjson_arr_get_first(children);
    }
    yyjson_val* sort = nullptr;
    auto mode = Mode::pass;
    if (string_field(source, "@type") == "sort") {
        sort = source;
        source = property(source, "source");
        mode = Mode::sort;
    }
    if (string_field(source, "@type") != "remoteSource") {
        return std::nullopt;
    }
    const auto input = scan_symbols(source, "outputs");
    auto keys = sort ? sort_keys(sort, input) : std::vector<SortKey>{};
    if (gather) {
        const auto scheme = property(gather, "partitioningScheme");
        const auto partition = property(scheme, "partitioning");
        const auto handle = property(partition, "handle");
        const auto system = property(handle, "connectorHandle");
        const auto function = string_field(system, "function");
        const auto inputs = only_element(gather, "inputs");
        if (string_field(gather, "scope") != "LOCAL" || string_field(gather, "type") != "GATHER" ||
            (function != "SINGLE" && !(function == "UNKNOWN" && string_field(system, "partitioning") == "FIXED")) ||
            present(handle, "catalogHandle") || !yyjson_is_false(property(handle, "scaleWriters")) ||
            !yyjson_is_false(property(scheme, "replicateNullsAndAny")) ||
            yyjson_arr_size(array_field(partition, "arguments")) != 0 ||
            scan_symbols(scheme, "outputLayout") != input || yyjson_arr_size(inputs) != input.size() ||
            (present(gather, "orderingScheme") && sort_keys(gather, input) != keys)) {
            throw std::invalid_argument("Expected a matching local GATHER for a sorted output");
        }
        for (std::size_t channel = 0; channel < input.size(); ++channel) {
            if (!(read_symbol(yyjson_arr_get(inputs, channel)) == input[channel])) {
                throw std::invalid_argument("Trino sorted local exchange changes output channels");
            }
        }
    }
    const auto exchange = string_field(source, "exchangeType");
    if ((exchange != "GATHER" && exchange != "REPARTITION") ||
        string_field(source, "retryPolicy") != "NONE") {
        throw std::invalid_argument("Unsupported Trino remote projection");
    }
    if (present(source, "orderingScheme")) {
        if (mode != Mode::pass || exchange != "GATHER") {
            throw std::invalid_argument("Unsupported ordered Trino RemoteSource composition");
        }
        mode = Mode::merge;
        keys = sort_keys(source, input);
    }
    RemoteProjectionPlan result{mode, {}, {}, std::move(keys)};
    const auto fragments = array_field(source, "sourceFragmentIds");
    for (std::size_t index = 0; index < yyjson_arr_size(fragments); ++index) {
        const auto fragment = value_string(yyjson_arr_get(fragments, index), "sourceFragmentIds");
        if (fragment.empty() || fragment.find_first_not_of("0123456789") != std::string_view::npos ||
            std::find(result.fragments.begin(), result.fragments.end(), fragment) != result.fragments.end()) {
            throw std::invalid_argument("Invalid Trino remote projection source fragment");
        }
        result.fragments.emplace_back(fragment);
    }
    if (result.fragments.empty() || result.fragments.size() > max_output_partitions) {
        throw std::invalid_argument("Unsupported Trino remote projection source count");
    }
    for (const auto symbol : input) {
        result.layout.push_back(block_type(symbol.type));
    }
    for (const auto symbol : layout) {
        result.output_channels.push_back(numeric_channel(input, symbol));
    }
    node = source;
    return result;
}

// 绑定 TopN 链并验证嵌套 PARTIAL TopN 的 count、排序键和 Local Exchange 必须一致。
// 函数返回的排序/投影通道已映射到最终 outputs；无法证明“各分区 TopN 合并等于全局 TopN”时拒绝。
BigintScanPlan decode_top_n(yyjson_val* root, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            std::string_view catalog_id)
{
    using Mode = RemoteProjectionPlan::Mode;
    const auto count = uint_field(node, "count");
    const auto step = string_field(node, "step");
    if (count > INT32_MAX || (step != "PARTIAL" && step != "FINAL" && step != "SINGLE") ||
        yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
        throw std::invalid_argument("Unsupported Trino TopN step, count or input source");
    }
    auto source = node;
    std::vector<ScanSymbol> exchange_layout;
    for (unsigned depth = 0;; ++depth) {
        if (depth == 8) {
            throw std::invalid_argument("Trino TopN exceeds the local operator depth limit");
        }
        source = property(source, "source");
        if (string_field(source, "@type") == "exchange") {
            const auto scheme = property(source, "partitioningScheme");
            const auto partitioning = property(scheme, "partitioning");
            const auto handle = property(property(partitioning, "handle"), "connectorHandle");
            const auto kind = string_field(source, "type");
            const auto function = string_field(handle, "function");
            const auto layout = scan_symbols(scheme, "outputLayout");
            const auto input = only_element(source, "inputs");
            if (string_field(source, "scope") != "LOCAL" ||
                !((kind == "GATHER" && function == "SINGLE") ||
                  (kind == "REPARTITION" && function == "ROUND_ROBIN")) ||
                !output_buckets(scheme).empty() || present(source, "orderingScheme") ||
                yyjson_arr_size(input) != layout.size() ||
                (!exchange_layout.empty() && exchange_layout != layout)) {
                throw std::invalid_argument("Expected an unordered identity local TopN exchange");
            }
            for (std::size_t channel = 0; channel < layout.size(); ++channel) {
                if (!(read_symbol(yyjson_arr_get(input, channel)) == layout[channel])) {
                    throw std::invalid_argument("Trino local TopN exchange changes channels");
                }
            }
            exchange_layout = layout;
            source = only_element(source, "sources");
        }
        if (string_field(source, "@type") != "topN") {
            break;
        }
        // 相同排序和 N 下，合并各本地分区的前 N 行等价于直接选取前 N 行。
        if (exchange_layout.empty() || string_field(source, "step") != "PARTIAL" ||
            uint_field(source, "count") != count || sort_keys(source, exchange_layout) != sort_keys(node, exchange_layout)) {
            throw std::invalid_argument("Incompatible nested Trino TopN");
        }
    }

    std::vector<ScanSymbol> inputs;
    BigintScanPlan plan;
    RemoteProjectionPlan top{Mode::top_n, {}, {}, {}, {}, static_cast<std::size_t>(count)};
    const auto kind = string_field(source, "@type");
    if (kind == "aggregation" && string_field(source, "step") == "FINAL") {
        inputs = exchange_layout.empty() ? aggregate_outputs(source, false) : exchange_layout;
        auto grouped = decode_grouped_aggregation(root, source, inputs, catalog_id, false);
        if (!grouped) {
            throw std::invalid_argument("Unsupported Trino TopN aggregate input");
        }
        plan = std::move(*grouped);
    } else if (kind == "remoteSource") {
        inputs = scan_symbols(source, "outputs");
        auto remote = remote_projection(source, inputs);
        if ((!exchange_layout.empty() && exchange_layout != inputs) || !remote || remote->mode != Mode::pass) {
            throw std::invalid_argument("Unsupported Trino TopN RemoteSource");
        }
        plan.source = string_field(source, "id");
        top.fragments = std::move(remote->fragments);
    } else {
        throw std::invalid_argument("Expected an aggregation or RemoteSource below Trino TopN");
    }
    top.ordering = sort_keys(node, inputs);
    for (const auto symbol : inputs) {
        top.layout.push_back(block_type(symbol.type));
    }
    for (const auto symbol : outputs) {
        top.output_channels.push_back(numeric_channel(inputs, symbol));
    }
    if (plan.grouped_aggregation) {
        plan.top_n_after_aggregation = std::move(top);
    } else {
        plan.remote_projection = std::move(top);
    }
    return plan;
}

// 绑定无 TIES、无预排序要求的 Limit。最终 Limit 必须落在 SINGLE Task；PARTIAL Limit 只允许
// 随 TableScan 下推，不能直接覆盖 RemoteSource，否则无法保证跨分区行数和顺序语义。
BigintScanPlan decode_limit(yyjson_val* fragment, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            const std::vector<std::string_view>& output_names, std::string_view catalog_id)
{
    const auto partial = property(node, "partial");
    if (!yyjson_is_bool(partial) || present(node, "tiesResolvingScheme") ||
        (present(node, "preSortedInputs") && yyjson_arr_size(array_field(node, "preSortedInputs")) != 0) ||
        (present(node, "requiresPreSortedInputs") &&
         yyjson_arr_size(array_field(node, "requiresPreSortedInputs")) != 0)) {
        throw std::invalid_argument("Unsupported Trino Limit ordering contract");
    }
    BigintScanPlan plan;
    plan.row_limit = uint_field(node, "count");
    auto source = property(node, "source");
    const auto handle = property(fragment, "partitioning");
    const auto system = property(handle, "connectorHandle");
    const bool single = !present(handle, "catalogHandle") && yyjson_is_false(property(handle, "scaleWriters")) &&
        string_field(system, "partitioning") == "SINGLE" && string_field(system, "function") == "SINGLE";
    if (yyjson_is_false(partial) && !single) {
        throw std::invalid_argument("Trino final Limit requires a single input Task");
    }
    if (yyjson_arr_size(array_field(fragment, "partitionedSources")) != 0) {
        plan.typed_projection = true;
        return bind_scan(std::move(plan), fragment, source, outputs, output_names, catalog_id);
    }
    if (yyjson_is_true(partial)) {
        throw std::invalid_argument("Unsupported Trino partial Limit over RemoteSource");
    }
    if (string_field(source, "@type") == "exchange") {
        const auto scheme = property(source, "partitioningScheme");
        const auto layout = scan_symbols(scheme, "outputLayout");
        const auto inputs = only_element(source, "inputs");
        const auto local = only_element(source, "sources");
        const auto partition = property(scheme, "partitioning");
        const auto system = property(property(partition, "handle"), "connectorHandle");
        if (string_field(source, "scope") != "LOCAL" || string_field(source, "type") != "GATHER" ||
            string_field(system, "function") != "SINGLE" || !output_buckets(scheme).empty() ||
            present(source, "orderingScheme") || yyjson_arr_size(inputs) != layout.size() ||
            layout != scan_symbols(local, "outputs")) {
            throw std::invalid_argument("Expected an unordered identity local GATHER for Trino Limit");
        }
        for (std::size_t channel = 0; channel < layout.size(); ++channel) {
            if (!(read_symbol(yyjson_arr_get(inputs, channel)) == layout[channel])) {
                throw std::invalid_argument("Trino local Limit exchange changes channels");
            }
        }
        source = local;
    }
    auto remote = remote_projection(source, outputs);
    if (!remote || remote->mode != RemoteProjectionPlan::Mode::pass ||
        string_field(source, "exchangeType") != "GATHER") {
        throw std::invalid_argument("Expected an unordered RemoteSource below Trino final Limit");
    }
    plan.source = string_field(source, "id");
    plan.remote_projection = std::move(remote);
    return plan;
}

}
