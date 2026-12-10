// PlanFragment 顶层绑定入口。它读取输出分区合同，再按根节点类型分派到具体节点绑定器。
// 本函数在内部持有 yyjson 文档；绑定器返回的短期 string_view 只允许在本次调用内使用，
// 最终 BigintScanPlan 必须复制全部长期字符串、标量和表达式常量。

#include "plan/fragment.hpp"

#include "plan/expression/parser.hpp"
#include "plan/node/binding.hpp"

namespace xduckdb::plan {

using namespace detail;
using protocol::decode_scalar_block;

// 解析并校验完整 Fragment，生成执行层使用的 BigintScanPlan。
BigintScanPlan decode_bigint_scan_plan(std::string_view fragment, std::string_view catalog_id)
{
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(fragment.data(), fragment.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!doc || catalog_id.empty()) {
        throw std::invalid_argument("Invalid Trino PlanFragment or Iceberg catalog");
    }
    const auto root = yyjson_doc_get_root(doc.get());
    require_empty_object(root, "languageFunctions");
    const auto scheme = property(root, "outputPartitioningScheme");
    auto layout = scan_symbols(scheme, "outputLayout");
    const bool non_bigint = std::any_of(layout.begin(), layout.end(), [](const auto& symbol) {
        return symbol.type != "bigint";
    });
    std::vector<std::string_view> output;
    for (const auto& symbol : layout) {
        output.push_back(symbol.name);
    }
    const auto partitioning = property(scheme, "partitioning");
    const auto output_handle = property(property(partitioning, "handle"), "connectorHandle");
    const auto function = string_field(output_handle, "function");
    const bool hashed = function == "HASH";
    const bool round_robin = function == "ROUND_ROBIN";
    const bool broadcast = function == "BROADCAST";
    auto buckets = output_buckets(scheme);
    if ((hashed || round_robin) && buckets.empty()) {
        throw std::invalid_argument("Trino partitioned output requires a bucket mapping");
    }
    auto keys = hashed ? hash_channels(partitioning, layout) : std::vector<std::size_t>{};
    const auto hash_channel = keys.empty() ? 0 : keys.front();
    const bool typed_projection = non_bigint || keys.size() > 1 || round_robin || broadcast;
    auto scan = property(root, "root");
    if (string_field(scan, "@type") == "output") {
        if (scan_symbols(scan, "outputs") != layout) {
            throw std::invalid_argument("Trino output symbol differs from its partitioning layout");
        }
        scan = property(scan, "source");
    }
    if (string_field(scan, "@type") == "limit") {
        if (function != "SINGLE") {
            throw std::invalid_argument("Expected single-buffer Trino Limit output");
        }
        return decode_limit(root, scan, layout, output, catalog_id);
    }
    auto join_output_layout = layout;
    std::optional<ScanSymbol> unique_output;
    if (string_field(scan, "@type") == "assignUniqueId") {
        unique_output = read_symbol(property(scan, "idColumn"));
        if (unique_output->type != "bigint" || std::count(layout.begin(), layout.end(), *unique_output) != 1) {
            throw std::invalid_argument("Expected a BIGINT output for Trino AssignUniqueId");
        }
        join_output_layout.erase(std::find(join_output_layout.begin(), join_output_layout.end(), *unique_output));
        scan = property(scan, "source");
        if (string_field(scan, "@type") != "join" || join_output_layout.empty()) {
            throw std::invalid_argument("Unsupported Trino AssignUniqueId source");
        }
    }
    if (string_field(scan, "@type") == "topN") {
        if (function != "SINGLE") {
            throw std::invalid_argument("Expected single-buffer Trino TopN output");
        }
        return decode_top_n(root, scan, layout, catalog_id);
    }
    auto remote = scan;
    if (auto projection = remote_projection(remote, layout)) {
        if (yyjson_arr_size(array_field(root, "partitionedSources")) != 0 ||
            (projection->mode != RemoteProjectionPlan::Mode::pass && !buckets.empty())) {
            throw std::invalid_argument("Trino remote projection has incompatible split or ordering contracts");
        }
        BigintScanPlan plan;
        plan.source = string_field(remote, "id");
        plan.buckets = std::move(buckets);
        plan.hash_channels = std::move(keys);
        plan.round_robin = round_robin;
        plan.broadcast = broadcast;
        plan.remote_projection = std::move(projection);
        return plan;
    }
    if (auto window = bind_window(root, scan, layout)) {
        window->buckets = std::move(buckets);
        window->hash_channels = std::move(keys);
        window->round_robin = round_robin;
        window->broadcast = broadcast;
        return std::move(*window);
    }
    if (auto grouped = decode_grouped_aggregation(root, scan, layout, catalog_id)) {
        const auto& aggregate = *grouped->grouped_aggregation;
        if ((aggregate.partial && !aggregate.keys.empty() && !hashed) || (!aggregate.partial && hashed) ||
            (aggregate.keys.empty() && (hashed || round_robin))) {
            throw std::invalid_argument("Unsupported Trino grouped aggregation output partitioning");
        }
        grouped->buckets = std::move(buckets);
        grouped->hash_channels = std::move(keys);
        grouped->round_robin = round_robin;
        grouped->broadcast = broadcast;
        return std::move(*grouped);
    }
    if (layout.size() == 1 && buckets.empty()) {
        if (auto decimal_sum = decode_decimal_sum(root, scan, layout.front(), catalog_id)) {
            decimal_sum->broadcast = broadcast;
            return std::move(*decimal_sum);
        }
    }
    auto join = scan;
    yyjson_val* join_project = nullptr;
    yyjson_val* join_filter = nullptr;
    if (string_field(join, "@type") == "project") {
        join_project = property(property(join, "assignments"), "assignments");
        join = property(join, "source");
    }
    if (string_field(join, "@type") == "filter") {
        join_filter = property(join, "predicate");
        join = property(join, "source");
    }
    if (string_field(join, "@type") == "join") {
        auto join_layout = join_output_layout;
        if (join_project) {
            for (auto& output : join_layout) {
                const auto assignment = property(join_project, symbol_key(output).c_str());
                if (string_field(assignment, "@type") != "reference" || string_field(assignment, "type") != output.type) {
                    throw std::invalid_argument("Trino join projection requires type-preserving references");
                }
                output = read_symbol(assignment);
            }
        }
        BigintScanPlan plan;
        // 聚合输入绑定会构造自身计划，Join 操作归当前 Fragment。
        bind_join(plan, root, join, join_layout, catalog_id, 0, join_filter);
        if (unique_output) {
            plan.output_projection = bind_projection(nullptr, layout, join_layout, unique_output);
        }
        plan.operation = BigintScanPlan::Operation::join;
        plan.buckets = std::move(buckets);
        plan.hash_channels = std::move(keys);
        plan.round_robin = round_robin;
        plan.broadcast = broadcast;
        return plan;
    }
    auto operation = BigintScanPlan::Operation::scan;
    if (auto aggregate = bind_bigint_aggregation(root, scan, output, operation, buckets, hash_channel, typed_projection)) {
        return std::move(*aggregate);
    }
    BigintScanPlan plan;
    plan.operation = operation;
    plan.buckets = std::move(buckets);
    plan.hash_channel = hash_channel;
    plan.hash_channels = std::move(keys);
    plan.typed_projection = typed_projection;
    plan.round_robin = round_robin;
    plan.broadcast = broadcast;
    return bind_scan(std::move(plan), root, scan, layout, output, catalog_id);
}

// 将 Iceberg split 的分区 Block 按 Fragment 中登记的 spec 解码，并校验分区约束。
PartitionValues bind_partition_values(const BigintScanPlan& plan, const iceberg::Split& split)
{
    if (plan.partition_specs.empty()) {
        if (!split.partition_blocks.empty()) {
            throw std::invalid_argument("Iceberg split has partition values without a known spec");
        }
        return {};
    }
    const auto found = split.spec_id ? plan.partition_specs.find(*split.spec_id) : plan.partition_specs.end();
    if (found == plan.partition_specs.end() || found->second.size() != split.partition_blocks.size()) {
        throw std::invalid_argument("Iceberg split does not match its partition spec");
    }
    PartitionValues values;
    for (std::size_t index = 0; index < found->second.size(); ++index) {
        const auto& field = found->second[index];
        values.emplace(field.field_id, decode_scalar_block(split.partition_blocks[index], field.type == iceberg::ColumnType::varchar));
    }
    for (const auto& [id, expected] : plan.partition_constraints) {
        if (values.at(id) != expected) {
            throw std::invalid_argument("Iceberg split does not satisfy the enforced partition domain");
        }
    }
    return values;
}

}
