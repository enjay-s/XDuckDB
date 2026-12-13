// Join 节点绑定：校验分布类型、等值键、LOCAL exchange、RemoteSource、过滤和输出布局。
// 不支持的 Join 形态必须在首包绑定阶段拒绝，不能进入执行后产生错误结果。

#include "plan/node/binding.hpp"

#include "plan/expression/parser.hpp"
#include "plan/function/scalar.hpp"
#include "plan/type/mapping.hpp"

namespace xduckdb::plan::detail {

// 校验 Join 输入前的 LOCAL exchange 不改变符号，并确认 HASH 仅使用 Join 键。
std::vector<ScanSymbol> join_exchange_layout(yyjson_val* node, const std::vector<ScanSymbol>& join_keys,
                                           bool distinct)
{
    const auto input = only_element(node, "inputs");
    const auto scheme = property(node, "partitioningScheme");
    const auto layout = scan_symbols(scheme, "outputLayout");
    const auto partitioning = property(scheme, "partitioning");
    const auto handle = property(property(partitioning, "handle"), "connectorHandle");
    const bool hashed = string_field(node, "type") == "REPARTITION";
    if (string_field(node, "scope") != "LOCAL" ||
        (hashed ? join_keys.empty() : distinct || string_field(node, "type") != "GATHER") ||
        present(node, "orderingScheme") || !output_buckets(scheme).empty() ||
        string_field(handle, "function") != (hashed ? "HASH" : "SINGLE") ||
        yyjson_arr_size(input) != layout.size()) {
        throw std::invalid_argument("Expected a single identity local exchange for the join");
    }
    if (hashed) {
        for (const auto channel : hash_channels(partitioning, layout)) {
            if (std::find(join_keys.begin(), join_keys.end(), layout[channel]) == join_keys.end()) {
                throw std::invalid_argument("Local Join exchange hashes a non-key channel");
            }
        }
    }
    for (std::size_t index = 0; index < layout.size(); ++index) {
        if (!(read_symbol(yyjson_arr_get(input, index)) == layout[index])) {
            throw std::invalid_argument("Unexpected local join exchange channel mapping");
        }
    }
    return layout;
}

// 跳过可选 LOCAL exchange 后要求节点是指定 exchangeType 且 retryPolicy=NONE 的 RemoteSource。
yyjson_val* join_remote(yyjson_val* node, std::string_view exchange, bool distinct = false,
                       const std::vector<ScanSymbol>& join_keys = {})
{
    if (string_field(node, "@type") == "exchange") {
        const auto layout = join_exchange_layout(node, join_keys, distinct);
        node = only_element(node, "sources");
        if (scan_symbols(node, "outputs") != layout) {
            throw std::invalid_argument("Unexpected local join exchange input layout");
        }
    }
    if (string_field(node, "@type") != "remoteSource" || string_field(node, "exchangeType") != exchange ||
        string_field(node, "retryPolicy") != "NONE" || present(node, "orderingScheme")) {
        throw std::invalid_argument("Expected an unordered partitioned RemoteSource for the join");
    }
    return node;
}

// 合并左右 Join 输出符号并限制总通道数。
std::vector<ScanSymbol> join_outputs(yyjson_val* join)
{
    auto outputs = scan_symbols(join, "leftOutputSymbols", true);
    const auto right = scan_symbols(join, "rightOutputSymbols", true);
    outputs.insert(outputs.end(), right.begin(), right.end());
    if (outputs.empty() || outputs.size() > max_bigint_channels) {
        throw std::invalid_argument("Unsupported Trino join output width");
    }
    return outputs;
}

// 解码 Join 类型、逻辑分布、物理输入布局、等值条件、非等值 residual 和可选输入布局。
//
// 所有 yyjson 指针都只在当前 TaskUpdate 文档存活期间使用，函数会把 node id、fragment id、
// 类型和表达式复制进 BigintJoinPlan。local_left/right_input_layout 非空时表示调用方已经完成
// 局部子树绑定，本函数不再重复解析对应 RemoteSource。residual 仅借用 JSON 节点；当左右都存在
// filter 时，INNER 拒绝合并两个 residual，外连接则分别保留为 residual 与 match_filter。
// verified_distribution 非空时表示调用方已经按真实 Exchange 和 RemoteSource 校验物理布局，
// 并显式确认 Join 的逻辑 distributionType 必须等于该值。当前只接受两类精确 q21 形态：
// Run156 是 LEFT/REPLICATED 配 GATHER + REPLICATE，Run157 是 RIGHT/PARTITIONED 配
// LOCAL HASH REPARTITION。调用方仍须校验 Join 类型和外连接安全性。
// residual_left_layout/residual_right_layout 必须覆盖 residual 实际引用的全部物理列，包括未
// 出现在 Join rightOutputSymbols 中的右侧列。
BigintJoinPlan decode_join(yyjson_val* join, const std::vector<ScanSymbol>& output,
                          yyjson_val* left_input = nullptr, const std::vector<ScanSymbol>& left_input_layout = {},
                          yyjson_val* residual = nullptr, bool partitioned_local_input = false,
                          const std::vector<ScanSymbol>& right_input_layout = {},
                          bool left_broadcast = false, std::string_view verified_distribution = {},
                          const std::vector<ScanSymbol>& residual_left_layout = {},
                          const std::vector<ScanSymbol>& residual_right_layout = {})
{
    const bool local_left = left_input != nullptr;
    require_empty_object(join, "dynamicFilters");
    const auto type = string_field(join, "type");
    using Kind = BigintJoinPlan::Kind;
    Kind kind;
    if (type == "INNER") kind = Kind::inner;
    else if (type == "LEFT") kind = Kind::left;
    else if (type == "RIGHT") kind = Kind::right;
    else if (type == "FULL") kind = Kind::full;
    else throw std::invalid_argument("Unsupported Trino join type");

    const bool physical_replicated = left_broadcast || (local_left && !partitioned_local_input);
    const std::string_view declared_distribution = string_field(join, "distributionType");
    const std::string_view expected_distribution = physical_replicated ? "REPLICATED" : "PARTITIONED";
    const bool distribution_verified = !verified_distribution.empty();
    if ((distribution_verified ? declared_distribution != verified_distribution
                                : declared_distribution != expected_distribution) ||
        (left_broadcast && (kind == Kind::right || kind == Kind::full)) ||
        (!left_broadcast && physical_replicated && !distribution_verified &&
         (kind == Kind::right || kind == Kind::full)) ||
        present(join, "leftHashSymbol") || present(join, "rightHashSymbol") ||
        !yyjson_is_bool(property(join, "maySkipOutputDuplicates"))) {
        throw std::invalid_argument("Unsupported Trino equi-join distribution or filter");
    }
    const auto criteria = array_field(join, "criteria");
    const auto key_count = yyjson_arr_size(criteria);
    if (key_count > max_bigint_channels || (key_count == 0 && (!physical_replicated || kind != Kind::inner))) {
        throw std::invalid_argument("Unsupported Trino equi-join key count");
    }
    std::vector<ScanSymbol> left_keys, right_keys;
    for (std::size_t index = 0; index < key_count; ++index) {
        const auto pair = yyjson_arr_get(criteria, index);
        const auto l = read_symbol(property(pair, "left"));
        const auto r = read_symbol(property(pair, "right"));
        if (l.type != r.type) {
            throw std::invalid_argument("Trino join key types differ");
        }
        left_keys.push_back(l);
        right_keys.push_back(r);
    }
    auto left = local_left ? left_input : property(join, "left");
    std::vector<ScanSymbol> distinct_keys;
    if (!local_left && string_field(left, "@type") == "aggregation") {
        const auto grouping = property(left, "groupingSets");
        require_empty_object(left, "aggregations");
        if (string_field(left, "step") != "FINAL" || uint_field(grouping, "groupingSetCount") != 1 ||
            yyjson_arr_size(array_field(grouping, "globalGroupingSets")) != 0 ||
            yyjson_arr_size(array_field(left, "preGroupedSymbols")) != 0 || present(left, "groupIdSymbol")) {
            throw std::invalid_argument("Unsupported Trino join input aggregation");
        }
        distinct_keys = scan_symbols(grouping, "groupingKeys");
        left = property(left, "source");
    }
    if (!local_left) left = join_remote(left, "REPARTITION", !distinct_keys.empty(),
                                       distinct_keys.empty() ? left_keys : distinct_keys);
    auto right = property(join, "right");
    if (right_input_layout.empty()) {
        const bool replicate_right = !left_broadcast && physical_replicated && !distribution_verified;
        right = join_remote(right, replicate_right ? "REPLICATE" : "REPARTITION", false, right_keys);
    }
    const auto left_layout = local_left ? left_input_layout : scan_symbols(left, "outputs");
    const auto right_layout = right_input_layout.empty() ? scan_symbols(right, "outputs") : right_input_layout;
    if (!distinct_keys.empty() && (left_layout.size() != distinct_keys.size() ||
        !std::is_permutation(left_layout.begin(), left_layout.end(), distinct_keys.begin()))) {
        throw std::invalid_argument("Distinct join input must retain exactly its grouping keys");
    }
    const auto input = [&](yyjson_val* node, const auto& layout, const auto& keys, bool local) {
        JoinInput result{std::string(string_field(node, "id")),
            local ? std::string{} : std::string(value_string(only_element(node, "sourceFragmentIds"), "sourceFragmentIds")),
            layout.size(), {}};
        for (const auto symbol : layout) result.layout.push_back(block_type(symbol.type));
        for (const auto key : keys) result.keys.push_back(numeric_channel(layout, key));
        return result;
    };
    BigintJoinPlan result{input(left, left_layout, left_keys, local_left),
        input(right, right_layout, right_keys, !right_input_layout.empty()), {}, kind};
    result.left.broadcast = left_broadcast && left_input != nullptr;
    result.right.broadcast = !left_broadcast && physical_replicated && !distribution_verified &&
                             right_input_layout.empty();
    if (result.left.node.empty() || result.right.node.empty() || result.left.node == result.right.node ||
        (!local_left && result.left.fragment.empty()) || (right_input_layout.empty() && result.right.fragment.empty())) {
        throw std::invalid_argument("Expected two distinct join source nodes and valid fragments");
    }
    result.left.distinct = !distinct_keys.empty();
    if (present(join, "filter") && kind == Kind::inner) {
        if (residual) {
            throw std::invalid_argument("Unsupported combined Trino join predicates");
        }
        residual = property(join, "filter");
    }
    if (residual || present(join, "filter")) {
        auto inputs = residual_left_layout.empty() ? left_layout : residual_left_layout;
        const auto& residual_right = residual_right_layout.empty() ? right_layout : residual_right_layout;
        inputs.insert(inputs.end(), residual_right.begin(), residual_right.end());
        if (residual) result.filter = decode_expression(residual, "boolean", inputs);
        if (kind != Kind::inner && present(join, "filter")) {
            result.match_filter = decode_expression(property(join, "filter"), "boolean", inputs);
        }
    }
    std::vector<ScanSymbol> symbols;
    std::vector<std::size_t> channels;
    for (const auto symbol : scan_symbols(join, "leftOutputSymbols", true)) {
        symbols.push_back(symbol);
        channels.push_back(numeric_channel(left_layout, symbol));
    }
    for (const auto symbol : scan_symbols(join, "rightOutputSymbols", true)) {
        symbols.push_back(symbol);
        channels.push_back(left_layout.size() + numeric_channel(right_layout, symbol));
    }
    for (const auto symbol : output) {
        result.projection.push_back(channels[numeric_channel(symbols, symbol)]);
    }
    return result;
}

// 递归绑定 Join 管线并把当前 Join 追加到 plan.joins。
//
// depth 从 0 开始，达到 7 即拒绝，防止畸形或过深的嵌套 Join 消耗递归栈。该函数会按实际
// Trino 形态处理右输入上的嵌套 Join、UniqueId、聚合、Project/Filter 和 TableScan；每一层都
// 校验 source node 不重复，避免两个 Join 引用同一个 split source 后产生重复或错位输出。
// residual 由父 Join 借用，只允许在当前递归调用期间解码。
void bind_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* join,
               const std::vector<ScanSymbol>& outputs, std::string_view catalog_id, unsigned depth,
               yyjson_val* residual)
{
    if (depth >= 7) {
        throw std::invalid_argument("Trino join pipeline exceeds the depth limit");
    }
    auto left = property(join, "left");
    const auto right = property(join, "right");
    if (string_field(left, "@type") == "assignUniqueId" && string_field(right, "@type") == "exchange") {
        // Run156 的 q21 形态中，LEFT/REPLICATED 是逻辑分布。Trino 发现左侧 AssignUniqueId
        // 子树已按 Join 键分区，因此实际采用分区探测 Join；右侧保留 GATHER + REPLICATE。
        // 这里按真实 Exchange 和 RemoteSource 绑定，不能只凭 distributionType 广播右侧。
        if (depth != 0 || string_field(join, "type") != "LEFT") {
            throw std::invalid_argument("Unsupported left unique-id join shape");
        }
        const auto unique_symbol = read_symbol(property(left, "idColumn"));
        if (unique_symbol.type != "bigint") {
            throw std::invalid_argument("Trino AssignUniqueId must produce BIGINT");
        }
        const auto project = property(left, "source");
        const auto aggregate = property(project, "source");
        if (string_field(project, "@type") != "project" ||
            string_field(aggregate, "@type") != "aggregation" ||
            string_field(aggregate, "step") != "FINAL" ||
            yyjson_obj_size(property(aggregate, "aggregations")) != 0) {
            throw std::invalid_argument("Expected a reducing FINAL aggregation below left AssignUniqueId");
        }
        const auto assignments = property(property(project, "assignments"), "assignments");
        yyjson_obj_iter assignment_iterator = yyjson_obj_iter_with(assignments);
        while (const auto key = yyjson_obj_iter_next(&assignment_iterator)) {
            const auto expression = yyjson_obj_iter_get_val(key);
            if (string_field(expression, "@type") != "reference" &&
                string_field(expression, "@type") != "constant") {
                throw std::invalid_argument("Left UniqueId projection requires references or constants");
            }
        }

        const auto criteria = array_field(join, "criteria");
        std::vector<ScanSymbol> right_keys;
        for (std::size_t index = 0; index < yyjson_arr_size(criteria); ++index) {
            right_keys.push_back(read_symbol(property(yyjson_arr_get(criteria, index), "right")));
        }
        const auto right_layout = join_exchange_layout(right, right_keys, false);
        const auto right_remote = only_element(right, "sources");
        if (string_field(right_remote, "@type") != "remoteSource" ||
            (string_field(right_remote, "exchangeType") != "REPLICATE" &&
             string_field(right_remote, "exchangeType") != "REPARTITION") ||
            string_field(right_remote, "retryPolicy") != "NONE" ||
            present(right_remote, "orderingScheme") ||
            scan_symbols(right_remote, "outputs") != right_layout) {
            throw std::invalid_argument("Expected a verified remote source under left UniqueId join exchange");
        }

        const auto left_layout = scan_symbols(join, "leftOutputSymbols", true);
        if (std::count(left_layout.begin(), left_layout.end(), unique_symbol) != 1) {
            throw std::invalid_argument("Left Join output must contain exactly one AssignUniqueId symbol");
        }
        const auto aggregate_layout = aggregate_outputs(aggregate, false);
        auto input = decode_grouped_aggregation(root, aggregate, aggregate_layout, catalog_id, false, false, true);
        if (!input || input->source.empty() || input->remote_fragment.empty() || !input->grouped_aggregation) {
            throw std::invalid_argument("Expected a remote reducing aggregation under left UniqueId");
        }

        auto binding = decode_join(join, outputs, left, left_layout, residual, true, right_layout,
                                   false, "REPLICATED");
        binding.left.node = input->source;
        binding.left.fragment = input->remote_fragment;
        binding.right.node = string_field(right_remote, "id");
        binding.right.fragment = value_string(only_element(right_remote, "sourceFragmentIds"), "sourceFragmentIds");
        binding.right.broadcast = string_field(right_remote, "exchangeType") == "REPLICATE";
        if (binding.left.node == binding.right.node) {
            throw std::invalid_argument("Trino join inputs cannot share a split source");
        }

        plan.upstream_aggregation = std::move(input->grouped_aggregation);
        plan.aggregate_join_right = false;
        plan.join_input_projection = bind_projection(assignments, left_layout, aggregate_layout, unique_symbol);
        plan.joins.push_back(std::move(binding));
        return;
    }
    if (string_field(right, "@type") == "exchange") {
        const auto sources = array_field(right, "sources");
        const auto child = yyjson_arr_get_first(sources);
        if (yyjson_arr_size(sources) == 1 && string_field(child, "@type") == "join") {
            std::vector<ScanSymbol> right_keys;
            const auto criteria = array_field(join, "criteria");
            for (std::size_t index = 0; index < yyjson_arr_size(criteria); ++index) {
                right_keys.push_back(read_symbol(property(yyjson_arr_get(criteria, index), "right")));
            }
            const auto layout = join_exchange_layout(right, right_keys);
            auto binding = decode_join(join, outputs, nullptr, {}, residual, false, layout);
            bind_join(plan, root, child, layout, catalog_id, depth + 1);
            binding.previous_output_on_right = true;
            plan.joins.push_back(std::move(binding));
            return;
        }
        if (yyjson_arr_size(sources) == 1 && string_field(child, "@type") == "assignUniqueId") {
            const auto symbol = read_symbol(property(child, "idColumn"));
            const auto project = property(child, "source");
            const auto aggregate = property(project, "source");
        const auto right_scheme = property(right, "partitioningScheme");
        const auto right_layout = scan_symbols(right_scheme, "outputLayout");
        const auto right_partition = property(right_scheme, "partitioning");
        const auto right_handle = property(property(right_partition, "handle"), "connectorHandle");
        const auto right_channels = only_element(right, "inputs");
        const bool physical_repartition = string_field(right, "type") == "REPARTITION" &&
            string_field(right, "scope") == "LOCAL" &&
            string_field(right_handle, "function") == "HASH" &&
            output_buckets(right_scheme).empty();
        if (depth != 0 || symbol.type != "bigint" || string_field(project, "@type") != "project" ||
            string_field(aggregate, "@type") != "aggregation" || string_field(aggregate, "step") != "FINAL" ||
            present(right, "orderingScheme") || yyjson_arr_size(right_channels) != right_layout.size()) {
            throw std::invalid_argument("Unsupported Trino unique id input to Join");
        }
        const auto criteria = array_field(join, "criteria");
        std::vector<ScanSymbol> join_keys;
        for (std::size_t index = 0; index < yyjson_arr_size(criteria); ++index) {
            join_keys.push_back(read_symbol(property(yyjson_arr_get(criteria, index), "right")));
        }
        const auto aggregate_layout = aggregate_outputs(aggregate, false);
        auto input = decode_grouped_aggregation(root, aggregate, aggregate_layout, catalog_id, false, false, true);
        if (!input || input->remote_fragment.empty()) {
            throw std::invalid_argument("Expected a remote aggregation under Trino unique id");
        }
        if (physical_repartition) {
            const auto expected_keys = hash_channels(right_partition, right_layout);
            for (const auto key : expected_keys) {
                if (std::find(join_keys.begin(), join_keys.end(), right_layout[key]) == join_keys.end()) {
                    throw std::invalid_argument("Local UniqueId exchange hashes a non-key channel");
                }
            }
            numeric_channel(right_layout, symbol);
            for (std::size_t index = 0; index < right_layout.size(); ++index) {
                if (!(read_symbol(yyjson_arr_get(right_channels, index)) == right_layout[index])) {
                    throw std::invalid_argument("Trino local Join exchange changes channels");
                }
            }
        } else {
            throw std::invalid_argument("Expected local HASH REPARTITION above Trino unique id");
        }
        auto binding = decode_join(join, outputs, nullptr, {}, residual, false, right_layout,
                                   false, "PARTITIONED");
        if (binding.left.node == input->source) {
            throw std::invalid_argument("Trino join inputs cannot share a split source");
        }
        binding.right.node = input->source;
        binding.right.fragment = input->remote_fragment;
        binding.right.broadcast = !physical_repartition;
        plan.upstream_aggregation = std::move(input->grouped_aggregation);
        plan.aggregate_join_right = true;
        plan.join_input_projection = bind_projection(property(property(project, "assignments"), "assignments"),
                                                     right_layout, aggregate_layout, symbol);
        plan.joins.push_back(std::move(binding));
        return;
        }
    }
    if (string_field(right, "@type") == "project" || string_field(right, "@type") == "aggregation") {
        auto aggregate = right;
        std::vector<ScanSymbol> layout;
        if (string_field(right, "@type") == "project") {
            const auto assignments = property(property(right, "assignments"), "assignments");
            auto iterator = yyjson_obj_iter_with(assignments);
            while (const auto key = yyjson_obj_iter_next(&iterator)) {
                const auto expression = yyjson_obj_iter_get_val(key);
                const auto kind = string_field(expression, "@type");
                if (kind != "reference" && kind != "constant") {
                    throw std::invalid_argument("Trino Join aggregate input project requires references or constants");
                }
                const auto type = string_field(expression, "type");
                const auto name = value_string(key, "projected symbol");
                const auto prefix = std::to_string(type.size()) + "|" + std::string(type) + "|";
                if (name.substr(0, prefix.size()) != prefix || name.size() == prefix.size()) {
                    throw std::invalid_argument("Trino Join aggregate input project changes a symbol type");
                }
                layout.push_back({name.substr(prefix.size()), type});
            }
            aggregate = property(right, "source");
            if (string_field(aggregate, "@type") == "filter") aggregate = property(aggregate, "source");
        }
        if (string_field(aggregate, "@type") != "aggregation" || string_field(aggregate, "step") != "FINAL") {
            throw std::invalid_argument("Expected grouped FINAL on the Trino Join right input");
        }
        if (layout.empty()) layout = aggregate_outputs(aggregate, false);
        auto input = decode_grouped_aggregation(root, right, layout, catalog_id, false, false, true);
        if (!input || input->remote_fragment.empty() || !input->grouped_aggregation) {
            throw std::invalid_argument("Expected a remote aggregation on the Trino Join right input");
        }
        auto binding = decode_join(join, outputs, nullptr, {}, residual, false, layout);
        if (binding.left.node == input->source) {
            throw std::invalid_argument("Trino join inputs cannot share a split source");
        }
        binding.right.node = input->source;
        binding.right.fragment = input->remote_fragment;
        plan.upstream_aggregation = std::move(input->grouped_aggregation);
        plan.aggregate_join_right = true;
        plan.joins.push_back(std::move(binding));
        return;
    }
    if (string_field(left, "@type") == "join") {
        const auto inputs = join_outputs(left);
        bind_join(plan, root, left, inputs, catalog_id, depth + 1);
        plan.joins.push_back(decode_join(join, outputs, left, inputs, residual));
        const auto& current = plan.joins.back();
        for (std::size_t index = 0; index + 1 < plan.joins.size(); ++index) {
            if (plan.joins[index].right.node == current.right.node || plan.joins.front().left.node == current.right.node) {
                throw std::invalid_argument("Repeated Trino join pipeline split source");
            }
        }
        return;
    }
    if (string_field(left, "@type") == "aggregation" &&
        (yyjson_obj_size(property(left, "aggregations")) != 0 || string_field(left, "step") == "PARTIAL")) {
        const auto step = string_field(left, "step");
        const bool partial = step == "PARTIAL";
        const bool partitioned = string_field(join, "distributionType") == "PARTITIONED";
        if ((partitioned && step != "FINAL") || (!partial && step != "FINAL")) {
            throw std::invalid_argument("Unsupported Trino aggregation step below Join");
        }
        const auto aggregate_layout = aggregate_outputs(left, partial);
        auto input = decode_grouped_aggregation(root, left, aggregate_layout, catalog_id, false, partial, true);
        if (!input || (partial ? input->columns.empty() : input->remote_fragment.empty())) {
            throw std::invalid_argument("Unsupported Trino aggregation input for broadcast join");
        }
        auto binding = decode_join(join, outputs, left, aggregate_layout, residual, partitioned);
        if (input->source == binding.right.node) {
            throw std::invalid_argument("Trino join inputs cannot share a split source");
        }
        binding.left.node = input->source;
        binding.left.fragment = input->remote_fragment;
        plan = std::move(*input);
        plan.upstream_aggregation = std::move(plan.grouped_aggregation);
        plan.grouped_aggregation.reset();
        plan.joins.push_back(std::move(binding));
        return;
    }
    yyjson_val* assignments = nullptr;
    yyjson_val* predicate = nullptr;
    if (string_field(left, "@type") == "project") {
        assignments = property(property(left, "assignments"), "assignments");
        left = property(left, "source");
    }
    if (string_field(left, "@type") == "filter") {
        predicate = property(left, "predicate");
        left = property(left, "source");
    }
    if (string_field(left, "@type") == "join") {
        const auto input = join_outputs(left);
        auto projected = input;
        if (assignments) {
            projected.clear();
            yyjson_obj_iter iterator = yyjson_obj_iter_with(assignments);
            while (const auto key = yyjson_obj_iter_next(&iterator)) {
                const auto expression = yyjson_obj_iter_get_val(key);
                if (string_field(expression, "@type") != "reference") {
                    throw std::invalid_argument("Trino join input project requires references");
                }
                const auto symbol = read_symbol(expression);
                numeric_channel(input, symbol);
                const auto name = value_string(key, "projected symbol");
                const auto prefix = std::to_string(symbol.type.size()) + "|" + std::string(symbol.type) + "|";
                if (name.substr(0, prefix.size()) != prefix || name.size() == prefix.size() ||
                    name.substr(prefix.size()) != symbol.name) {
                    throw std::invalid_argument("Trino join input project must preserve symbols");
                }
                projected.push_back(symbol);
            }
        }
        bind_join(plan, root, left, projected, catalog_id, depth + 1, predicate);
        auto binding = decode_join(join, outputs, left, projected, residual);
        if (binding.right.node == plan.joins.front().left.node ||
            std::any_of(plan.joins.begin(), plan.joins.end(), [&](const auto& other) {
                return other.right.node == binding.right.node;
            })) {
            throw std::invalid_argument("Repeated Trino join pipeline split source");
        }
        plan.joins.push_back(std::move(binding));
        return;
    }
    if (string_field(left, "@type") != "tableScan") {
        if (assignments || predicate || yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
            throw std::invalid_argument("Unsupported Trino join input plan");
        }
        plan.joins.push_back(decode_join(join, outputs, nullptr, {}, residual));
        return;
    }

    const auto inputs = bind_aggregate_scan(plan, root, left, catalog_id);
    const auto handle = read_only_iceberg_handle(left, catalog_id);
    const auto domains = array_field(property(handle, "unenforcedPredicate"), "columnDomains");
    for (std::size_t index = 0; index < yyjson_arr_size(domains); ++index) {
        plan.scan_constraints.push_back(decode_scan_domain(yyjson_arr_get(domains, index), plan.columns, inputs));
    }
    if (predicate) {
        if (auto like = like_filter(predicate)) {
            const auto channel = numeric_channel(inputs, like->column);
            plan.like = iceberg::LikePredicate{plan.columns[channel], std::move(like->pattern), std::move(like->escape), like->negated};
        } else {
            plan.scan_filter = decode_expression(predicate, "boolean", inputs);
        }
    }
    if (!assignments) {
        plan.joins.push_back(decode_join(join, outputs, left, inputs, residual));
        return;
    }

    const auto count = yyjson_obj_size(assignments);
    if (count == 0 || count > max_bigint_channels) {
        throw std::invalid_argument("Unsupported Trino join scan projection width");
    }
    std::vector<ScanSymbol> projected;
    yyjson_obj_iter iterator = yyjson_obj_iter_with(assignments);
    while (const auto key = yyjson_obj_iter_next(&iterator)) {
        const auto expression = yyjson_obj_iter_get_val(key);
        if (string_field(expression, "@type") != "reference") {
            throw std::invalid_argument("Trino join scan projection requires type-preserving references");
        }
        const auto input = read_symbol(expression);
        const auto wire_key = value_string(key, "projected symbol");
        const auto prefix = std::to_string(input.type.size()) + "|" + std::string(input.type) + "|";
        if (wire_key.substr(0, prefix.size()) != prefix || wire_key.size() == prefix.size()) {
            throw std::invalid_argument("Trino join scan projection changes a symbol type");
        }
        projected.push_back({wire_key.substr(prefix.size()), input.type});
        plan.scan_output.push_back(numeric_channel(inputs, input));
    }
    plan.joins.push_back(decode_join(join, outputs, left, projected, residual));
}

// 绑定 Trino null-aware anti join 的 REPLICATED semi-mark 形态。这里不只检查节点名，还确认
// 谓词是 NOT(semiJoinMarker)、两侧键类型相同且右侧是指定的广播 RemoteSource；任何不满足都拒绝。
std::vector<ScanSymbol> bind_null_aware_anti_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* node,
                                                 yyjson_val* predicate, std::string_view catalog_id)
{
    const auto left = property(node, "source");
    const auto mark = read_symbol(property(node, "semiJoinOutput"));
    if (!predicate || string_field(left, "@type") != "join" || mark.type != "boolean" ||
        string_field(node, "distributionType") != "REPLICATED" || present(node, "dynamicFilterId") ||
        present(node, "sourceHashSymbol") || present(node, "filteringSourceHashSymbol")) {
        throw std::invalid_argument("Unsupported Trino null-aware anti join input");
    }
    const auto negated = decode_expression(predicate, "boolean", {mark});
    if (negated.operation != ScalarExpression::Op::negate ||
        negated.arguments.size() != 1 || negated.arguments.front().operation != ScalarExpression::Op::input) {
        throw std::invalid_argument("Expected NOT directly over the Trino semi join marker");
    }
    const auto left_key = read_symbol(property(node, "sourceJoinSymbol"));
    const auto right_key = read_symbol(property(node, "filteringSourceJoinSymbol"));
    if (left_key.type != right_key.type) {
        throw std::invalid_argument("Trino semi join key types differ");
    }
    const auto right = join_remote(property(node, "filteringSource"), "REPLICATE", false, {right_key});
    const auto right_layout = scan_symbols(right, "outputs");
    const auto left_layout = join_outputs(left);
    bind_join(plan, root, left, left_layout, catalog_id, 1);
    BigintJoinPlan binding;
    binding.left = {std::string(string_field(left, "id")), {}, left_layout.size(), {numeric_channel(left_layout, left_key)}};
    binding.right = {std::string(string_field(right, "id")),
        std::string(value_string(only_element(right, "sourceFragmentIds"), "sourceFragmentIds")),
        right_layout.size(), {numeric_channel(right_layout, right_key)}};
    binding.right.broadcast = true;
    if (binding.right.node.empty() || binding.right.fragment.empty() || binding.right.node == plan.joins.front().left.node ||
        std::any_of(plan.joins.begin(), plan.joins.end(), [&](const auto& join) { return join.right.node == binding.right.node; })) {
        throw std::invalid_argument("Invalid Trino semi join split source");
    }
    for (const auto symbol : right_layout) {
        binding.right.layout.push_back(block_type(symbol.type));
    }
    for (std::size_t index = 0; index < left_layout.size(); ++index) {
        binding.left.layout.push_back(block_type(left_layout[index].type));
        binding.projection.push_back(index);
    }
    binding.null_aware_anti = true;
    plan.joins.push_back(std::move(binding));
    return left_layout;
}

}
