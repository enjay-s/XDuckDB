// TableScan 绑定：校验 Iceberg v2 句柄、字段 ID、类型和可下推 ScanDomain。

#include "plan/node/binding.hpp"

#include "plan/expression/parser.hpp"
#include "plan/function/scalar.hpp"
#include "plan/operator/binary.hpp"
#include "plan/type/mapping.hpp"

namespace xduckdb::plan::detail {

using protocol::decode_scalar_block;
using protocol::decode_variable_block;
using protocol::require_empty_scalar_block;

// 校验 Trino 484 REST Catalog 透传的表级存储属性。读路径以每个 split 的 fileFormat 和
// Parquet footer 为准，因此这里只确认不会把默认数据文件改成非 Parquet，并拒绝无法安全
// 忽略的未知写入属性。属性值必须是字符串，避免把异常协议形态静默当成可忽略元数据。
void validate_storage_properties(yyjson_val* storage)
{
    if (!storage || yyjson_is_null(storage)) {
        return;
    }
    if (!yyjson_is_obj(storage)) {
        throw std::invalid_argument("Unsupported Iceberg storage properties");
    }
    std::size_t index, count;
    yyjson_val *key, *value;
    yyjson_obj_foreach(storage, index, count, key, value) {
        const auto name = value_string(key, "storage property name");
        const auto property_value = value_string(value, "storage property value");
        if (name == "write.format.default") {
            if (property_value != "PARQUET") {
                throw std::invalid_argument("Unsupported Iceberg storage properties");
            }
        } else if (name == "schema.name-mapping.default" || name == "write.parquet.compression-codec") {
            // 这两个属性只描述列名映射提示或写入压缩设置；当前扫描仍按 field ID 和
            // Parquet footer 读取，因此保留字符串合同但不改变执行计划。
        } else {
            throw std::invalid_argument("Unsupported Iceberg storage properties");
        }
    }
}

// 校验扫描句柄属于当前 Catalog、是 Iceberg v2 DATA 表且存储格式为 Parquet。
yyjson_val* read_only_iceberg_handle(yyjson_val* scan, std::string_view catalog_id,
                                     std::optional<std::uint64_t> row_limit)
{
    const auto table = property(scan, "table");
    const auto handle = property(table, "connectorHandle");
    if (string_field(table, "catalogHandle") != catalog_id ||
        string_field(handle, "tableType") != "DATA" || uint_field(handle, "formatVersion") != 2) {
        throw std::invalid_argument("Expected an Iceberg v2 data table");
    }
    // Trino 484 会在 REST Catalog 表句柄里携带 nameMappingJson。当前执行层仍只按 Iceberg field ID
    // 绑定 Parquet 顶层列；如果实际文件缺少 field ID，Parquet schema 校验会失败，不在此处误判支持按名字补 ID。
    // Iceberg 484 仅用此提示裁剪 split 规划。显式 LimitNode 仍负责输出行数。
    if (present(handle, "limit") && (!row_limit || uint_field(handle, "limit") != *row_limit)) {
        throw std::invalid_argument("Iceberg pushed limit does not match the bound LimitNode");
    }
    validate_storage_properties(yyjson_obj_get(handle, "storageProperties"));
    return handle;
}

// 从 assignment 读取顶层 Iceberg 字段身份并转换为内部列投影。
iceberg::ColumnProjection iceberg_field(yyjson_val* assignments, ScanSymbol symbol)
{
    const auto assignment = property(assignments, symbol_key(symbol).c_str());
    if (string_field(assignment, "type") != symbol.type || string_field(assignment, "baseType") != symbol.type ||
        yyjson_arr_size(array_field(assignment, "path")) != 0) {
        throw std::invalid_argument("Expected a top-level Iceberg assignment of the declared type");
    }
    const auto identity = property(assignment, "baseColumnIdentity");
    const auto id = uint_field(identity, "id");
    if (string_field(identity, "typeCategory") != "PRIMITIVE" || id == 0 || id > INT32_MAX) {
        throw std::invalid_argument("Invalid Iceberg field identity");
    }
    auto result = scan_type(symbol.type);
    result.field_id = static_cast<std::int32_t>(id);
    return result;
}

// 解码 Iceberg sortedRanges 约束为执行层 ScanDomain 端点，用于后续文件或 row group 裁剪。
ScanDomain decode_scan_domain(yyjson_val* item, const std::vector<iceberg::ColumnProjection>& columns,
                              const std::vector<ScanSymbol>& inputs)
{
    const auto column = property(item, "column");
    const auto id = uint_field(property(column, "baseColumnIdentity"), "id");
    const auto field = std::find_if(columns.begin(), columns.end(), [&](const auto& value) { return value.field_id == id; });
    if (field == columns.end() || yyjson_arr_size(array_field(column, "path")) != 0 ||
        string_field(column, "baseType") != string_field(column, "type")) {
        throw std::invalid_argument("Iceberg constraint must bind to a projected top-level field");
    }
    const auto channel = static_cast<std::size_t>(field - columns.begin());
    const auto type = inputs[channel].type;
    const auto domain = property(item, "domain");
    const auto null_allowed = property(domain, "nullAllowed");
    const auto values = property(domain, "values");
    const auto bounds = array_field(values, "inclusive");
    const auto count = yyjson_arr_size(bounds);
    if (!yyjson_is_bool(null_allowed) || string_field(column, "type") != type ||
        string_field(values, "type") != type || string_field(values, "@type") != "sortable" ||
        count % 2 != 0 || count > 256) {
        throw std::invalid_argument("Unsupported Iceberg range constraint");
    }
    const auto encoded = string_field(values, "sortedRanges");
    std::vector<ExpressionConstant> endpoints(count);
    if (type == "varchar") {
        auto block = decode_variable_block(encoded, count);
        for (std::size_t index = 0; index < count; ++index) {
            if (block[index]) {
                endpoints[index] = std::move(*block[index]);
            }
        }
    } else {
        const auto block = numeric_block(type, encoded, count);
        for (std::size_t index = 0; index < count; ++index) {
            if (const auto value = numeric_value(block, index)) {
                endpoints[index] = *value;
            }
        }
    }
    ScanDomain result{channel, yyjson_is_true(null_allowed), {}};
    for (std::size_t index = 0; index < count; index += 2) {
        const auto lower = yyjson_arr_get(bounds, index);
        const auto upper = yyjson_arr_get(bounds, index + 1);
        if (!yyjson_is_bool(lower) || !yyjson_is_bool(upper)) {
            throw std::invalid_argument("Invalid Iceberg numeric range bound");
        }
        result.ranges.push_back({std::move(endpoints[index]), std::move(endpoints[index + 1]),
                                 yyjson_is_true(lower), yyjson_is_true(upper)});
    }
    return result;
}

std::vector<ScanSymbol> bind_aggregate_scan(BigintScanPlan& plan, yyjson_val* root, yyjson_val* scan,
                                           std::string_view catalog_id)
{
    if (string_field(scan, "@type") != "tableScan" || !yyjson_is_false(property(scan, "updateTarget")) ||
        value_string(only_element(root, "partitionedSources"), "partitionedSources") != string_field(scan, "id")) {
        throw std::invalid_argument("Expected a read-only Iceberg aggregate scan");
    }
    const auto handle = read_only_iceberg_handle(scan, catalog_id);
    const auto specs = property(handle, "partitionSpecJsons");
    if (yyjson_arr_size(array_field(property(handle, "enforcedPredicate"), "columnDomains")) != 0 ||
        !yyjson_is_obj(specs) || yyjson_obj_size(specs) != 1) {
        throw std::invalid_argument("Expected one unpartitioned Iceberg spec for aggregation");
    }
    auto iterator = yyjson_obj_iter_with(specs);
    const auto key = yyjson_obj_iter_next(&iterator);
    const auto text = value_string(yyjson_obj_iter_get_val(key), "partitionSpecJsons");
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> spec(
        yyjson_read(text.data(), text.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    const auto spec_root = spec ? yyjson_doc_get_root(spec.get()) : nullptr;
    // 时间旅行的表句柄可以省略 specId。仍按唯一的 spec 校验每个实际 split。
    const auto spec_id = uint_field(spec_root, "spec-id");
    if (spec_id > INT32_MAX || value_string(key, "specId") != std::to_string(spec_id) ||
        (present(handle, "specId") && uint_field(handle, "specId") != spec_id) ||
        yyjson_arr_size(array_field(spec_root, "fields")) != 0) {
        throw std::invalid_argument("Expected an unpartitioned Iceberg aggregate scan");
    }
    plan.source = string_field(scan, "id");
    plan.partition_specs.try_emplace(spec_id);
    const auto inputs = scan_symbols(scan, "outputSymbols");
    const auto assignments = property(scan, "assignments");
    if (yyjson_obj_size(assignments) != inputs.size()) {
        throw std::invalid_argument("Iceberg scan assignments differ from its declared symbols");
    }
    for (const auto input : inputs) {
        plan.columns.push_back(iceberg_field(assignments, input));
    }
    return inputs;
}

// 把 TableScan 及其上方有限层 Project/Filter 绑定为不可变扫描计划。
//
// plan 按值传入以保留上层 Fragment 已确定的 operation、row_limit 和分桶信息；本函数只修改
// 并返回该副本。root/scan 指向本次 TaskUpdate 的 yyjson 文档，函数内创建的 Iceberg schema 与
// partition spec 文档由 unique_ptr 持有并在返回前释放，列身份、类型和约束则复制到 plan。
// layout/output 是上层声明的符号合同；输出宽度、字段 ID、schema 类型、分区 spec 和过滤域任一
// 不一致都会抛 invalid_argument。投影最多穿透 4 层，超过深度或出现非引用计算投影时改走表达式绑定。
BigintScanPlan bind_scan(BigintScanPlan plan, yyjson_val* root, yyjson_val* scan,
                         const std::vector<ScanSymbol>& layout, const std::vector<std::string_view>& output,
                         std::string_view catalog_id)
{
    const auto operation = plan.operation;
    const bool grouped = operation == BigintScanPlan::Operation::partial_distinct || operation == BigintScanPlan::Operation::partial_group_sum;
    if ((grouped && plan.buckets.empty()) || (operation == BigintScanPlan::Operation::partial_sum && !plan.buckets.empty())) {
        throw std::invalid_argument("Unsupported Iceberg scan output partitioning");
    }
    auto projection = layout;
    if (operation != BigintScanPlan::Operation::scan) {
        projection.clear();
        for (const auto symbol : output) {
            projection.push_back({symbol, "bigint"});
        }
    }
    std::array<ProjectionScope, 4> scan_scopes{};
    std::size_t scan_scope_count = 0;
    bool computed_scan_projection = false;
    auto projection_source = scan;
    if (operation == BigintScanPlan::Operation::scan && string_field(scan, "@type") == "project") {
        while (string_field(projection_source, "@type") == "project") {
            if (scan_scope_count == scan_scopes.size()) {
                throw std::invalid_argument("Trino scan projection exceeds the depth limit");
            }
            auto& scope = scan_scopes[scan_scope_count];
            scope.assignments = property(property(projection_source, "assignments"), "assignments");
            if (scan_scope_count != 0) {
                scan_scopes[scan_scope_count - 1].source = &scope;
            }
            ++scan_scope_count;
            projection_source = property(projection_source, "source");
        }
        computed_scan_projection = scan_scope_count > 1 ||
            std::any_of(projection.begin(), projection.end(), [&](const auto& symbol) {
                return string_field(property(scan_scopes.front().assignments, symbol_key(symbol).c_str()), "@type") != "reference";
            });
    }
    if (computed_scan_projection) {
        scan = projection_source;
    } else if (string_field(scan, "@type") == "project") {
        const auto assignments = property(property(scan, "assignments"), "assignments");
        for (auto& symbol : projection) {
            const auto expression = property(assignments, symbol_key(symbol).c_str());
            if (string_field(expression, "@type") != "reference" || string_field(expression, "type") != symbol.type) {
                throw std::invalid_argument("Iceberg scan projection requires type-preserving references");
            }
            symbol = read_symbol(expression);
        }
        scan = property(scan, "source");
    }
    std::optional<SymbolComparison> filter;
    std::optional<LikeFilter> like;
    yyjson_val* numeric_filter = nullptr;
    if (string_field(scan, "@type") == "filter") {
        const auto predicate = property(scan, "predicate");
        like = like_filter(predicate);
        if (!like) {
            filter = scan_column_comparison(predicate);
            if (!filter) {
                numeric_filter = predicate;
            }
        }
        scan = property(scan, "source");
    }
    if (string_field(scan, "@type") != "tableScan" || !yyjson_is_false(property(scan, "updateTarget"))) {
        throw std::invalid_argument("Expected a read-only Iceberg BIGINT TableScan");
    }
    const auto node = string_field(scan, "id");
    if (node.empty() || value_string(only_element(root, "partitionedSources"), "partitionedSources") != node) {
        throw std::invalid_argument("Trino Fragment does not declare the scan source");
    }
    const auto iceberg = read_only_iceberg_handle(scan, catalog_id, plan.row_limit);
    const auto constraints = array_field(property(iceberg, "unenforcedPredicate"), "columnDomains");
    const auto assignments = property(scan, "assignments");
    const auto declared = scan_symbols(scan, "outputSymbols");
    if (yyjson_obj_size(assignments) != declared.size()) {
        throw std::invalid_argument("Iceberg scan assignments differ from its declared symbols");
    }
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> schema(nullptr, yyjson_doc_free);
    if (present(iceberg, "tableSchemaJson")) {
        const auto schema_json = string_field(iceberg, "tableSchemaJson");
        schema.reset(yyjson_read(schema_json.data(), schema_json.size(), YYJSON_READ_NOFLAG));
        if (!schema || string_field(yyjson_doc_get_root(schema.get()), "type") != "struct") {
            throw std::invalid_argument("Expected an Iceberg table schema");
        }
    }
    const auto field_projection = [&](ScanSymbol symbol) {
        if (std::count(declared.begin(), declared.end(), symbol) != 1) {
            throw std::invalid_argument("Iceberg scan does not declare the projected symbol");
        }
        auto result = iceberg_field(assignments, symbol);
        if (schema) {
            const auto fields = array_field(yyjson_doc_get_root(schema.get()), "fields");
            std::size_t index, count;
            yyjson_val* field;
            yyjson_arr_foreach(fields, index, count, field) {
                if (uint_field(field, "id") == static_cast<std::uint64_t>(result.field_id)) {
                    std::string expected(symbol.type);
                    if (result.type == iceberg::ColumnType::bigint) expected = "long";
                    if (result.type == iceberg::ColumnType::varchar) expected = "string";
                    if (result.type == iceberg::ColumnType::integer) expected = "int";
                    if (result.type == iceberg::ColumnType::decimal) {
                        expected = "decimal(" + std::to_string(result.precision) + ", " + std::to_string(result.scale) + ")";
                    }
                    result.missing_is_null = yyjson_equals_str(yyjson_obj_get(field, "type"), expected.c_str()) &&
                        yyjson_is_false(property(field, "required")) && !present(field, "initial-default");
                    break;
                }
            }
        }
        return result;
    };
    const bool evaluate_filter = numeric_filter || yyjson_arr_size(constraints) != 0;
    std::vector<iceberg::ColumnProjection> columns;
    for (const auto symbol : evaluate_filter || computed_scan_projection ? declared : projection) {
        columns.push_back(field_projection(symbol));
    }
    std::optional<iceberg::ColumnComparison> predicate;
    if (filter) {
        predicate = iceberg::ColumnComparison{field_projection(filter->left), field_projection(filter->right), filter->operation};
    }
    plan.source = node;
    plan.columns = std::move(columns);
    plan.predicate = predicate;
    if (computed_scan_projection) {
        plan.typed_projection = true;
        plan.scan_projection = bind_projection(scan_scopes.front().assignments, layout, declared, {}, scan_scopes.front().source);
    }
    if (evaluate_filter) {
        if (!computed_scan_projection) {
            for (const auto symbol : projection) {
                plan.scan_output.push_back(numeric_channel(declared, symbol));
            }
        }
        if (numeric_filter) {
            plan.scan_filter = decode_expression(numeric_filter, "boolean", declared);
        }
        for (std::size_t index = 0; index < yyjson_arr_size(constraints); ++index) {
            plan.scan_constraints.push_back(decode_scan_domain(yyjson_arr_get(constraints, index), plan.columns, declared));
        }
    }
    if (like) {
        plan.like = iceberg::LikePredicate{field_projection(like->column), std::move(like->pattern),
                                           std::move(like->escape), like->negated};
    }
    if (present(iceberg, "partitionSpecJsons")) {
        const auto specs = property(iceberg, "partitionSpecJsons");
        if (!yyjson_is_obj(specs)) {
            throw std::invalid_argument("Expected Iceberg partition specs keyed by ID");
        }
        std::size_t index, count;
        yyjson_val *key, *value;
        yyjson_obj_foreach(specs, index, count, key, value) {
            const auto text = value_string(value, "partitionSpecJsons");
            std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> spec(
                yyjson_read(text.data(), text.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
            const auto spec_root = spec ? yyjson_doc_get_root(spec.get()) : nullptr;
            const auto id = uint_field(spec_root, "spec-id");
            if (id > INT32_MAX || value_string(key, "specId") != std::to_string(id)) {
                throw std::invalid_argument("Invalid Iceberg partition spec ID");
            }
            const auto fields = array_field(spec_root, "fields");
            if (yyjson_arr_size(fields) > max_bigint_channels) {
                throw std::invalid_argument("Too many Iceberg partition fields");
            }
            auto [inserted, unique] = plan.partition_specs.try_emplace(id);
            if (!unique) {
                throw std::invalid_argument("Duplicate Iceberg partition spec ID");
            }
            auto& partition_columns = inserted->second;
            std::size_t field_index, field_count;
            yyjson_val* field;
            yyjson_arr_foreach(fields, field_index, field_count, field) {
                const auto source = uint_field(field, "source-id");
                if (!schema || string_field(field, "transform") != "identity" || source == 0 || source > INT32_MAX ||
                    std::any_of(partition_columns.begin(), partition_columns.end(), [&](const auto& column) { return column.field_id == source; })) {
                    throw std::invalid_argument("Expected unique, top-level identity partition fields");
                }
                const auto schema_fields = array_field(yyjson_doc_get_root(schema.get()), "fields");
                std::string_view type;
                std::size_t i, n;
                yyjson_val* schema_field;
                yyjson_arr_foreach(schema_fields, i, n, schema_field) {
                    if (uint_field(schema_field, "id") == source) {
                        type = value_string(property(schema_field, "type"), "identity type");
                        break;
                    }
                }
                if (type != "long" && type != "string") {
                    throw std::invalid_argument("Expected a BIGINT or VARCHAR identity partition field");
                }
                partition_columns.push_back({static_cast<std::int32_t>(source),
                    type == "long" ? iceberg::ColumnType::bigint : iceberg::ColumnType::varchar});
            }
        }
    }
    const auto domains = array_field(property(iceberg, "enforcedPredicate"), "columnDomains");
    std::size_t domain_index, domain_count;
    yyjson_val* domain;
    yyjson_arr_foreach(domains, domain_index, domain_count, domain) {
        const auto column = property(domain, "column");
        const auto type = string_field(column, "type");
        const bool varchar = type == "varchar";
        const auto id = uint_field(property(column, "baseColumnIdentity"), "id");
        if ((!varchar && type != "bigint") || id == 0 || id > INT32_MAX || plan.partition_specs.empty() ||
            string_field(column, "baseType") != type || yyjson_arr_size(array_field(column, "path")) != 0 ||
            std::any_of(plan.partition_specs.begin(), plan.partition_specs.end(), [&](const auto& spec) {
                return std::none_of(spec.second.begin(), spec.second.end(), [&](const auto& field) {
                    return field.field_id == id && (field.type == iceberg::ColumnType::varchar) == varchar;
                });
            })) {
            throw std::invalid_argument("Iceberg enforced predicate must target an identity partition field");
        }
        const auto constraint = property(domain, "domain");
        const auto values = property(constraint, "values");
        const auto bounds = array_field(values, "inclusive");
        const auto encoded = string_field(values, "sortedRanges");
        const auto null_allowed = property(constraint, "nullAllowed");
        if (string_field(values, "@type") != "sortable" || string_field(values, "type") != type) {
            throw std::invalid_argument("Unsupported Iceberg partition domain encoding");
        }
        Scalar expected;
        if (yyjson_arr_size(bounds) == 0 && yyjson_is_true(null_allowed)) {
            require_empty_scalar_block(encoded, varchar);
        } else if (yyjson_arr_size(bounds) == 2 && yyjson_is_true(yyjson_arr_get(bounds, 0)) &&
                   yyjson_is_true(yyjson_arr_get(bounds, 1)) && yyjson_is_false(null_allowed)) {
            expected = decode_scalar_block(encoded, varchar, 2);
            if (std::holds_alternative<std::monostate>(expected)) {
                throw std::invalid_argument("Iceberg equality domain must have a non-NULL value");
            }
        } else {
            throw std::invalid_argument("Expected an Iceberg identity equality or IS NULL filter");
        }
        if (!plan.partition_constraints.emplace(id, std::move(expected)).second) {
            throw std::invalid_argument("Duplicate Iceberg partition domain");
        }
    }
    return plan;
}

}
