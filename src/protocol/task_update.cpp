#include "protocol/task_update.hpp"
#include "protocol/bigint_page.hpp"
#include "protocol/ipv4.hpp"

#include "yyjson.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <memory>
#include <stdexcept>

namespace xduckdb::protocol {
namespace {

using namespace duckdb_yyjson;

yyjson_val* property(yyjson_val* object, const char* key)
{
    const auto value = yyjson_obj_get(object, key);
    if (!value) {
        throw std::invalid_argument(std::string("Missing Trino field: ") + key);
    }
    return value;
}

std::string_view value_string(yyjson_val* value, const char* key)
{
    const auto string = yyjson_get_str(value);
    if (!string) {
        throw std::invalid_argument(std::string("Expected a Trino string: ") + key);
    }
    return {string, yyjson_get_len(value)};
}

std::string_view string_field(yyjson_val* object, const char* key)
{
    return value_string(property(object, key), key);
}

std::uint64_t uint_field(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_uint(value) || yyjson_get_uint(value) > INT64_MAX) {
        throw std::invalid_argument(std::string("Expected a nonnegative Trino long: ") + key);
    }
    return yyjson_get_uint(value);
}

void require_empty_object(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_obj(value) || yyjson_obj_size(value) != 0) {
        throw std::invalid_argument(std::string("Unsupported Trino field: ") + key);
    }
}

bool present(yyjson_val* object, const char* key)
{
    const auto value = yyjson_obj_get(object, key);
    return value && !yyjson_is_null(value);
}

yyjson_val* array_field(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_arr(value)) {
        throw std::invalid_argument(std::string("Expected a Trino array: ") + key);
    }
    return value;
}

yyjson_val* only_element(yyjson_val* object, const char* key)
{
    const auto array = array_field(object, key);
    if (yyjson_arr_size(array) != 1) {
        throw std::invalid_argument(std::string("Expected one entry in Trino field: ") + key);
    }
    return yyjson_arr_get_first(array);
}

std::string_view bigint_symbol(yyjson_val* value)
{
    const auto name = string_field(value, "name");
    if (name.empty() || string_field(value, "type") != "bigint") {
        throw std::invalid_argument("Expected a named Trino BIGINT symbol");
    }
    return name;
}

std::vector<std::string_view> bigint_symbols(yyjson_val* object, const char* key)
{
    const auto values = array_field(object, key);
    const auto size = yyjson_arr_size(values);
    if (size == 0 || size > max_bigint_channels) {
        throw std::invalid_argument("Trino BIGINT projection exceeds the supported channel count");
    }
    std::vector<std::string_view> symbols;
    symbols.reserve(size);
    for (std::size_t index = 0; index < size; ++index) {
        symbols.push_back(bigint_symbol(yyjson_arr_get(values, index)));
    }
    return symbols;
}

struct ScanSymbol {
    std::string_view name;
    std::string_view type;
    bool operator==(const ScanSymbol& other) const { return name == other.name && type == other.type; }
};

std::vector<ScanSymbol> scan_symbols(yyjson_val* object, const char* key)
{
    const auto values = array_field(object, key);
    const auto size = yyjson_arr_size(values);
    if (size == 0 || size > max_bigint_channels) {
        throw std::invalid_argument("Trino projection exceeds the supported channel count");
    }
    std::vector<ScanSymbol> symbols;
    for (std::size_t index = 0; index < size; ++index) {
        const auto symbol = yyjson_arr_get(values, index);
        const auto name = string_field(symbol, "name");
        const auto type = string_field(symbol, "type");
        if (name.empty() || (type != "bigint" && type != "varchar")) {
            throw std::invalid_argument("Expected a named BIGINT or VARCHAR scan symbol");
        }
        symbols.push_back({name, type});
    }
    return symbols;
}

IcebergSplit read_split(yyjson_val* scheduled, std::string_view node, std::string_view catalog)
{
    const auto split = property(scheduled, "split");
    const auto handle = string_field(split, "catalogHandle");
    if (handle != catalog || string_field(scheduled, "planNodeId") != node) {
        throw std::invalid_argument("Split catalog or plan node differs from the task assignment");
    }
    const auto input = property(split, "connectorSplit");
    if (string_field(input, "fileFormat") != "PARQUET" ||
        present(input, "fileFirstRowId") || present(input, "parquetFileDecryptionData")) {
        throw std::invalid_argument("Expected an Iceberg v2 Parquet split without encryption");
    }
    iceberg::Split file{std::string(string_field(input, "path")), uint_field(input, "start"),
                        uint_field(input, "length"), uint_field(input, "fileSize")};
    if (file.path.empty() || file.start > file.file_size || file.length > file.file_size - file.start) {
        throw std::invalid_argument("Invalid Iceberg split bounds");
    }
    if (present(input, "specId")) {
        const auto spec = uint_field(input, "specId");
        if (spec > INT32_MAX) {
            throw std::invalid_argument("Invalid Iceberg split spec ID");
        }
        file.spec_id = spec;
    }
    const auto blocks = array_field(input, "partitionValues");
    if (yyjson_arr_size(blocks) > max_bigint_channels) {
        throw std::invalid_argument("Too many Iceberg partition values");
    }
    std::size_t block_index, block_count;
    yyjson_val* block;
    yyjson_arr_foreach(blocks, block_index, block_count, block) {
        file.partition_blocks.emplace_back(value_string(block, "partitionValues"));
    }
    const auto deletes = array_field(input, "deletes");
    const auto count = yyjson_arr_size(deletes);
    if (count > iceberg::max_position_delete_files) {
        throw std::invalid_argument("Too many Iceberg position delete files for a split");
    }
    if (count != 0) {
        file.record_count = uint_field(input, "fileRecordCount");
        file.data_location = file.path;
    }
    std::uint64_t total_rows = 0;
    for (std::size_t index = 0; index < count; ++index) {
        const auto entry = yyjson_arr_get(deletes, index);
        if (string_field(entry, "content") != "POSITION_DELETES" || string_field(entry, "format") != "PARQUET" ||
            yyjson_arr_size(array_field(entry, "equalityFieldIds")) != 0 ||
            present(entry, "contentOffset") || present(entry, "contentSizeInBytes") || present(entry, "parquetFileDecryptionData")) {
            throw std::invalid_argument("Expected a full, unencrypted Iceberg Parquet position delete file");
        }
        const auto rows = uint_field(entry, "recordCount");
        const auto size = uint_field(entry, "fileSizeInBytes");
        const auto path = string_field(entry, "path");
        if (path.empty() || path == file.path || size == 0 || rows > iceberg::max_position_delete_rows - total_rows) {
            throw std::invalid_argument("Invalid Iceberg position delete file or split delete budget exceeded");
        }
        total_rows += rows;
        file.position_deletes.push_back({std::string(path), size, rows});
    }
    return {uint_field(scheduled, "sequenceId"), std::move(file)};
}

RemoteSplit read_remote_split(yyjson_val* scheduled, std::string_view node)
{
    const auto split = property(scheduled, "split");
    const auto input = property(split, "connectorSplit");
    const auto exchange = property(input, "exchangeInput");
    const auto producer = string_field(exchange, "taskId");
    const auto location = string_field(exchange, "location");
    const bool tls = location.substr(0, 8) == "https://";
    const std::string_view scheme = tls ? "https://" : "http://";
    const auto slash = location.find('/', scheme.size());
    const auto colon = location.find(':', scheme.size());
    const auto path = "/v1/task/" + std::string(producer) + "/results/";
    if (string_field(scheduled, "planNodeId") != node || string_field(input, "@type") != "system:io.trino.split.RemoteSplit" ||
        string_field(exchange, "@type") != "direct" || producer.empty() || producer.size() > 150 ||
        producer.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string_view::npos ||
        location.substr(0, scheme.size()) != scheme || slash == std::string_view::npos || colon >= slash ||
        location.substr(slash, path.size()) != path) {
        throw std::invalid_argument("Expected a direct HTTP or HTTPS RemoteSplit");
    }
    const std::string host(location.substr(scheme.size(), colon - scheme.size()));
    if (!valid_ipv4(host)) {
        throw std::invalid_argument("Expected a numeric IPv4 RemoteSplit host");
    }
    std::uint16_t port = 0;
    const auto end = location.data() + slash;
    const auto parsed = std::from_chars(location.data() + colon + 1, end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || port == 0) {
        throw std::invalid_argument("Invalid Trino RemoteSplit port");
    }
    std::uint32_t buffer = 0;
    const auto buffer_text = location.substr(slash + path.size());
    const auto buffer_end = buffer_text.data() + buffer_text.size();
    const auto buffer_parsed = std::from_chars(buffer_text.data(), buffer_end, buffer);
    if (buffer_parsed.ec != std::errc{} || buffer_parsed.ptr != buffer_end ||
        buffer >= max_output_partitions || std::to_string(buffer) != buffer_text) {
        throw std::invalid_argument("Invalid Trino RemoteSplit buffer");
    }
    return {uint_field(scheduled, "sequenceId"), std::string(producer), port, buffer, host, tls};
}

std::vector<std::uint32_t> output_buckets(yyjson_val* scheme, std::string_view column)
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
    if (string_field(system, "partitioning") != "FIXED" || string_field(system, "function") != "HASH") {
        throw std::invalid_argument("Expected SINGLE or single-key FIXED/HASH Trino output");
    }
    const auto expression = property(only_element(partitioning, "arguments"), "expression");
    if (string_field(expression, "@type") != "reference" || bigint_symbol(expression) != column ||
        (present(scheme, "bucketToPartition") &&
         (!yyjson_is_arr(buckets) || yyjson_arr_size(buckets) == 0 || yyjson_arr_size(buckets) > 4096))) {
        throw std::invalid_argument("Unsupported Trino HASH key or bucket mapping");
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

std::size_t channel_of(const std::vector<std::string_view>& layout, std::string_view symbol)
{
    const auto channel = std::find(layout.begin(), layout.end(), symbol);
    if (channel == layout.end() || std::count(layout.begin(), layout.end(), symbol) != 1) {
        throw std::invalid_argument("Trino symbol must bind to exactly one channel");
    }
    return std::distance(layout.begin(), channel);
}

yyjson_val* join_remote(yyjson_val* node)
{
    if (string_field(node, "@type") == "exchange") {
        const auto input = only_element(node, "inputs");
        const auto scheme = property(node, "partitioningScheme");
        const auto layout = bigint_symbols(scheme, "outputLayout");
        if (string_field(node, "scope") != "LOCAL" || string_field(node, "type") != "GATHER" ||
            present(node, "orderingScheme") || !output_buckets(scheme, layout.front()).empty() ||
            string_field(property(property(property(scheme, "partitioning"), "handle"), "connectorHandle"), "function") != "SINGLE" ||
            yyjson_arr_size(input) != layout.size()) {
            throw std::invalid_argument("Expected a single identity local GATHER for the join");
        }
        for (std::size_t index = 0; index < layout.size(); ++index) {
            if (bigint_symbol(yyjson_arr_get(input, index)) != layout[index]) {
                throw std::invalid_argument("Unexpected local join exchange channel mapping");
            }
        }
        node = only_element(node, "sources");
        if (bigint_symbols(node, "outputs") != layout) {
            throw std::invalid_argument("Unexpected local join exchange input layout");
        }
    }
    if (string_field(node, "@type") != "remoteSource" || string_field(node, "exchangeType") != "REPARTITION" ||
        string_field(node, "retryPolicy") != "NONE" || present(node, "orderingScheme")) {
        throw std::invalid_argument("Expected an unordered partitioned RemoteSource for the join");
    }
    return node;
}

BigintJoinPlan decode_join(yyjson_val* join, const std::vector<std::string_view>& output)
{
    require_empty_object(join, "dynamicFilters");
    if (string_field(join, "type") != "INNER" || string_field(join, "distributionType") != "PARTITIONED" ||
        present(join, "filter") || present(join, "leftHashSymbol") || present(join, "rightHashSymbol") ||
        !yyjson_is_false(property(join, "maySkipOutputDuplicates"))) {
        throw std::invalid_argument("Expected an unfiltered partitioned INNER join");
    }
    const auto criteria = only_element(join, "criteria");
    const auto left = join_remote(property(join, "left"));
    const auto right = join_remote(property(join, "right"));
    const auto left_layout = bigint_symbols(left, "outputs");
    const auto right_layout = bigint_symbols(right, "outputs");
    const auto input = [&](yyjson_val* node, const auto& layout, const char* key) {
        return JoinInput{std::string(string_field(node, "id")),
            std::string(value_string(only_element(node, "sourceFragmentIds"), "sourceFragmentIds")),
            layout.size(), channel_of(layout, bigint_symbol(property(criteria, key)))};
    };
    BigintJoinPlan result{input(left, left_layout, "left"), input(right, right_layout, "right"), {}};
    if (result.left.node.empty() || result.right.node.empty() || result.left.node == result.right.node ||
        result.left.fragment.empty() || result.right.fragment.empty()) {
        throw std::invalid_argument("Expected two distinct join source nodes and valid fragments");
    }
    std::vector<std::string_view> symbols;
    std::vector<std::size_t> channels;
    for (const auto symbol : bigint_symbols(join, "leftOutputSymbols")) {
        symbols.push_back(symbol);
        channels.push_back(channel_of(left_layout, symbol));
    }
    for (const auto symbol : bigint_symbols(join, "rightOutputSymbols")) {
        symbols.push_back(symbol);
        channels.push_back(left_layout.size() + channel_of(right_layout, symbol));
    }
    for (const auto symbol : output) {
        result.projection.push_back(channels[channel_of(symbols, symbol)]);
    }
    return result;
}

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

struct SymbolComparison {
    std::string_view left;
    std::string_view right;
    iceberg::Comparison operation;
};

SymbolComparison filter_input(yyjson_val* node)
{
    const auto predicate = property(node, "predicate");
    const auto function = property(predicate, "function");
    const auto signature = property(function, "signature");
    const auto args = array_field(predicate, "arguments");
    const auto types = array_field(signature, "argumentTypes");
    if (string_field(predicate, "@type") != "call" || string_field(function, "catalogHandle") != "system:normal:system" ||
        string_field(function, "functionKind") != "SCALAR" || string_field(signature, "returnType") != "boolean" ||
        yyjson_arr_size(args) != 2 || yyjson_arr_size(types) != 2 ||
        !yyjson_equals_str(yyjson_arr_get(types, 0), "bigint") || !yyjson_equals_str(yyjson_arr_get(types, 1), "bigint")) {
        throw std::invalid_argument("Expected a built-in BIGINT comparison filter");
    }
    const auto left = yyjson_arr_get(args, 0);
    const auto right = yyjson_arr_get(args, 1);
    if (string_field(left, "@type") != "reference" || string_field(right, "@type") != "reference") {
        throw std::invalid_argument("Expected BIGINT comparison operands bound to scan columns");
    }
    const auto id = string_field(function, "functionId");
    auto operation = iceberg::Comparison::equal;
    if (id == "$operator$less_than<t:orderable>(t,t):boolean") {
        operation = iceberg::Comparison::less;
    } else if (id == "$operator$less_than_or_equal<t:orderable>(t,t):boolean") {
        operation = iceberg::Comparison::less_equal;
    } else if (id != "$operator$equal<t:comparable>(t,t):boolean") {
        throw std::invalid_argument("Unsupported Trino BIGINT comparison function");
    }
    return {bigint_symbol(left), bigint_symbol(right), operation};
}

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

}

TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id, bool static_s3)
{
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(json.data(), json.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!doc || catalog_id.empty()) {
        throw std::invalid_argument("Invalid Trino TaskUpdate JSON or Iceberg catalog");
    }
    const auto root = yyjson_doc_get_root(doc.get());
    require_empty_object(root, "extraCredentials");
    const auto credentials = property(root, "tableCredentials");
    if (!yyjson_is_obj(credentials)) {
        throw std::invalid_argument("Expected tableCredentials grouped by plan node");
    }
    // 484 的本地 Iceberg FileIO 也会发送一个凭据对象，其中两个容器均为空。
    yyjson_obj_iter credential_iter = yyjson_obj_iter_with(credentials);
    while (auto key = yyjson_obj_iter_next(&credential_iter)) {
        const auto credential = yyjson_obj_iter_get_val(key);
        if (string_field(credential, "@type") != "iceberg:io.trino.plugin.iceberg.IcebergTableCredentials" ||
            yyjson_obj_size(credential) != 3 || yyjson_arr_size(array_field(credential, "storageCredentials")) != 0) {
            throw std::invalid_argument("Unsupported Iceberg storage credentials");
        }
        const auto properties = property(credential, "fileIoProperties");
        if (!yyjson_is_obj(properties) || (!static_s3 && yyjson_obj_size(properties) != 0)) {
            throw std::invalid_argument("Unsupported Trino field: fileIoProperties");
        }
        // 与关闭 vended credentials 的 Trino REST connector 一样，读取采用部署配置。
        // 不复制或解释 Coordinator 下发的 FileIO 属性及其中的 REST 凭据。
    }
    require_empty_object(root, "dynamicFilterDomains");
    const auto speculative = property(root, "speculative");
    if (present(root, "exchangeEncryptionKey") || !yyjson_is_false(speculative)) {
        throw std::invalid_argument("Unsupported encrypted or speculative Trino task");
    }

    TaskUpdate result;
    const auto fragment = yyjson_obj_get(root, "fragment");
    if (fragment && !yyjson_is_null(fragment)) {
        if (!yyjson_is_obj(fragment)) {
            throw std::invalid_argument("Expected a Trino PlanFragment object");
        }
        std::unique_ptr<char, decltype(&free)> fragment_json(
            yyjson_val_write(fragment, YYJSON_WRITE_NOFLAG, nullptr), free);
        if (!fragment_json) {
            throw std::runtime_error("Could not serialize Trino PlanFragment");
        }
        result.fragment = fragment_json.get();
    }
    const auto assignments = array_field(root, "splitAssignments");
    size_t index, count;
    yyjson_val* assignment;
    yyjson_arr_foreach(assignments, index, count, assignment) {
        const auto end = property(assignment, "noMoreSplits");
        if (!yyjson_is_bool(end)) {
            throw std::invalid_argument("Expected a boolean noMoreSplits");
        }
        SplitAssignment source{std::string(string_field(assignment, "planNodeId")), {},
                               yyjson_get_bool(end)};
        const auto splits = array_field(assignment, "splits");
        size_t split_index, split_count;
        yyjson_val* split;
        yyjson_arr_foreach(splits, split_index, split_count, split) {
            const auto handle = string_field(property(split, "split"), "catalogHandle");
            if (handle == "$remote:normal:remote") {
                source.splits.emplace_back(read_remote_split(split, source.plan_node));
            } else {
                source.splits.emplace_back(read_split(split, source.plan_node, catalog_id));
            }
        }
        result.assignments.push_back(std::move(source));
    }
    return result;
}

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
    const bool varchar_projection = std::any_of(layout.begin(), layout.end(), [](const auto& symbol) {
        return symbol.type == "varchar";
    });
    std::vector<std::string_view> output;
    for (const auto& symbol : layout) {
        output.push_back(symbol.name);
    }
    auto column = output.front();
    const auto output_handle = property(property(property(scheme, "partitioning"), "handle"), "connectorHandle");
    if (varchar_projection && string_field(output_handle, "function") != "SINGLE") {
        throw std::invalid_argument("VARCHAR projection requires SINGLE output");
    }
    std::size_t hash_channel = 0;
    if (string_field(output_handle, "function") == "HASH") {
        const auto argument = property(only_element(property(scheme, "partitioning"), "arguments"), "expression");
        hash_channel = channel_of(output, bigint_symbol(argument));
    }
    auto buckets = output_buckets(scheme, output[hash_channel]);
    if (string_field(output_handle, "function") == "HASH" && buckets.empty()) {
        throw std::invalid_argument("Trino HASH output requires a bucket mapping");
    }
    auto scan = property(root, "root");
    if (string_field(scan, "@type") == "output") {
        if (scan_symbols(scan, "outputs") != layout) {
            throw std::invalid_argument("Trino output symbol differs from its partitioning layout");
        }
        scan = property(scan, "source");
    }
    if (varchar_projection && string_field(scan, "@type") != "tableScan") {
        throw std::invalid_argument("VARCHAR currently supports direct Iceberg TableScan projection");
    }
    if (string_field(scan, "@type") == "join") {
        if (!buckets.empty() || yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
            throw std::invalid_argument("Expected an exchange-only join fragment with single output");
        }
        BigintScanPlan plan;
        plan.operation = BigintScanPlan::Operation::join;
        plan.join = decode_join(scan, output);
        return plan;
    }
    auto operation = BigintScanPlan::Operation::scan;
    if (string_field(scan, "@type") == "aggregation") {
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
                output_buckets(partition, column);
                scan = only_element(scan, "sources");
            }
            if (!buckets.empty() || string_field(scan, "@type") != "remoteSource" || string_field(scan, "exchangeType") != exchange ||
                string_field(scan, "retryPolicy") != "NONE" || present(scan, "orderingScheme") ||
                bigint_symbols(scan, "outputs") != output ||
                yyjson_arr_size(array_field(root, "partitionedSources")) != 0) {
                throw std::invalid_argument("Expected a single unsorted RemoteSource for final aggregation");
            }
            return {std::string(string_field(scan, "id")), {},
                    distinct ? BigintScanPlan::Operation::final_distinct :
                    grouped_sum ? BigintScanPlan::Operation::final_group_sum : BigintScanPlan::Operation::final_sum,
                    std::string(value_string(only_element(scan, "sourceFragmentIds"), "sourceFragmentIds")), {}, {}};
        } else {
            throw std::invalid_argument("Expected PARTIAL or FINAL BIGINT sum");
        }
    }
    const bool grouped = operation == BigintScanPlan::Operation::partial_distinct || operation == BigintScanPlan::Operation::partial_group_sum;
    if ((grouped && buckets.empty()) || (operation == BigintScanPlan::Operation::partial_sum && !buckets.empty())) {
        throw std::invalid_argument("Unsupported Iceberg scan output partitioning");
    }
    std::optional<SymbolComparison> filter;
    if (string_field(scan, "@type") == "filter") {
        filter = filter_input(scan);
        scan = property(scan, "source");
    }
    if (string_field(scan, "@type") != "tableScan" || !yyjson_is_false(property(scan, "updateTarget"))) {
        throw std::invalid_argument("Expected a read-only Iceberg BIGINT TableScan");
    }
    const auto node = string_field(scan, "id");
    if (node.empty() || value_string(only_element(root, "partitionedSources"), "partitionedSources") != node) {
        throw std::invalid_argument("Trino Fragment does not declare the scan source");
    }
    const auto table = property(scan, "table");
    const auto iceberg = property(table, "connectorHandle");
    if (string_field(table, "catalogHandle") != catalog_id ||
        string_field(iceberg, "tableType") != "DATA" || uint_field(iceberg, "formatVersion") != 2 ||
        present(iceberg, "limit") || present(iceberg, "nameMappingJson")) {
        throw std::invalid_argument("Expected an Iceberg v2 data table without pushed limit or name mapping");
    }
    if (yyjson_arr_size(array_field(property(iceberg, "unenforcedPredicate"), "columnDomains")) != 0) {
        throw std::invalid_argument("Iceberg filter requires an executor that can enforce its predicates");
    }
    const auto storage = yyjson_obj_get(iceberg, "storageProperties");
    if (storage && !yyjson_is_null(storage)) {
        if (!yyjson_is_obj(storage) ||
            (yyjson_obj_size(storage) != 0 &&
             (yyjson_obj_size(storage) != 1 || string_field(storage, "write.format.default") != "PARQUET"))) {
            throw std::invalid_argument("Unsupported Iceberg storage properties");
        }
    }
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
        const auto symbol_key = std::to_string(symbol.type.size()) + "|" + std::string(symbol.type) + "|" + std::string(symbol.name);
        const auto assignment = property(assignments, symbol_key.c_str());
        if (string_field(assignment, "type") != symbol.type || string_field(assignment, "baseType") != symbol.type ||
            yyjson_arr_size(array_field(assignment, "path")) != 0) {
            throw std::invalid_argument("Expected a top-level Iceberg BIGINT assignment");
        }
        const auto identity = property(assignment, "baseColumnIdentity");
        const auto id = uint_field(identity, "id");
        if (string_field(identity, "typeCategory") != "PRIMITIVE" ||
            id == 0 || id > std::numeric_limits<std::int32_t>::max()) {
            throw std::invalid_argument("Invalid Iceberg BIGINT field identity");
        }
        const auto type = symbol.type == "bigint" ? iceberg::ColumnType::bigint : iceberg::ColumnType::varchar;
        iceberg::ColumnProjection result{static_cast<std::int32_t>(id), type};
        if (schema) {
            const auto fields = array_field(yyjson_doc_get_root(schema.get()), "fields");
            std::size_t index, count;
            yyjson_val* field;
            yyjson_arr_foreach(fields, index, count, field) {
                if (uint_field(field, "id") == id) {
                    const auto expected = type == iceberg::ColumnType::bigint ? "long" : "string";
                    result.missing_is_null = yyjson_equals_str(yyjson_obj_get(field, "type"), expected) &&
                        yyjson_is_false(property(field, "required")) && !present(field, "initial-default");
                    break;
                }
            }
        }
        return result;
    };
    if (!varchar_projection) {
        layout.clear();
        for (const auto symbol : output) {
            layout.push_back({symbol, "bigint"});
        }
    }
    std::vector<iceberg::ColumnProjection> columns;
    for (const auto symbol : layout) {
        columns.push_back(field_projection(symbol));
    }
    std::optional<iceberg::BigintPredicate> predicate;
    if (filter) {
        predicate = iceberg::BigintPredicate{field_projection({filter->left, "bigint"}),
                                            field_projection({filter->right, "bigint"}), filter->operation};
    }
    BigintScanPlan plan{std::string(node), std::move(columns), operation, {}, std::move(buckets), predicate, hash_channel, {}, varchar_projection};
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

OutputBuffers decode_output_buffers(std::string_view json)
{
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(json.data(), json.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!doc) {
        throw std::invalid_argument("Invalid Trino TaskUpdate JSON");
    }
    const auto output = property(yyjson_doc_get_root(doc.get()), "outputIds");
    const auto buffers = property(output, "buffers");
    const auto count = yyjson_obj_size(buffers);
    if (string_field(output, "@type") != "pipelined" || string_field(output, "type") != "PARTITIONED" ||
        !yyjson_is_true(property(output, "noMoreBufferIds")) || count == 0 || count > max_output_partitions) {
        throw std::invalid_argument("Expected finalized Trino partitioned output buffers");
    }
    for (std::size_t partition = 0; partition < count; ++partition) {
        if (uint_field(buffers, std::to_string(partition).c_str()) != partition) {
            throw std::invalid_argument("Expected Trino output buffer IDs to match contiguous partition IDs");
        }
    }
    return {uint_field(output, "version"), static_cast<std::uint32_t>(count)};
}

}
