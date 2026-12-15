#include "protocol/task_update.hpp"

#include "protocol/bigint_page.hpp"
#include "protocol/ipv4.hpp"
#include "protocol/json_fields.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace xduckdb::protocol {

namespace {

using namespace duckdb_yyjson;
using namespace json;

// 解析 Trino 人类可读内存量（B、kB、MB 等）。小数按二进制单位换算并四舍五入，结果限制在 int64 范围内。
// 输入只来自可信 Coordinator 的 Session 配置，但仍按字符串合同解析；非法单位或溢出必须
// 转成 invalid_argument，避免把畸形内存配置静默收敛成默认额度。
std::uint64_t data_size(std::string_view text)
{
    constexpr std::string_view whitespace = " \t\n\r\f\v";
    constexpr std::array<std::string_view, 7> units{"B", "kB", "MB", "GB", "TB", "PB", "EB"};
    const auto invalid = [] { return std::invalid_argument("Invalid Trino query_max_memory_per_node"); };
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) throw invalid();
    text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
    const auto split = text.find_first_not_of("0123456789.");
    if (split == std::string_view::npos || split == 0 || text.front() == '.' || text[split - 1] == '.') {
        throw invalid();
    }
    const auto unit = text.find_first_not_of(whitespace, split);
    const auto match = std::find(units.begin(), units.end(), text.substr(unit));
    if (match == units.end()) throw invalid();
    const auto multiplier = UINT64_C(1) << (10 * (match - units.begin()));
    const auto end = text.data() + split;
    if (text.substr(0, split).find('.') == std::string_view::npos) {
        std::uint64_t integer = 0;
        const auto parsed = std::from_chars(text.data(), end, integer);
        if (parsed.ec != std::errc{} || parsed.ptr != end || integer > INT64_MAX / multiplier) throw invalid();
        return integer * multiplier;
    }
    double quantity = 0;
    const auto parsed = std::from_chars(text.data(), end, quantity, std::chars_format::fixed);
    const auto rounded = std::floor(quantity * static_cast<double>(multiplier) + 0.5);
    if (parsed.ec != std::errc{} || parsed.ptr != end || rounded > static_cast<double>(INT64_MAX)) throw invalid();
    return std::min<std::uint64_t>(static_cast<std::uint64_t>(rounded), INT64_MAX);
}

// 解析一个非 null 的 SplitWeight JSON 值。Trino 484 的 @JsonValue 输出裸整数
// raw value，标准权重为 100；小数、负数或零都属于协议错误，null 由调用方按缺失处理。
std::int64_t parse_split_weight_value(yyjson_val* value)
{
    if (!value || yyjson_is_null(value)) {
        return standard_split_weight;
    }
    if (!yyjson_is_int(value)) {
        throw std::invalid_argument("Expected an integer Trino splitWeight raw value");
    }
    const std::int64_t weight = yyjson_get_sint(value);
    if (weight <= 0) {
        throw std::invalid_argument("Trino splitWeight must be greater than zero");
    }
    return weight;
}

// 读取 TaskUpdate 中一个 metadata Split 的权重。Iceberg 的 connectorSplit 显式携带
// 该字段，外层 io.trino.metadata.Split 的 getter 也会序列化同值；RemoteSplit 自身
// 不覆盖默认权重，但外层仍可能出现该字段。两个位置都存在时必须一致，防止协议对象
// 在边界上被改写成不同权重。
std::int64_t split_weight(yyjson_val* metadata_split, yyjson_val* connector_split)
{
    const auto outer_value = yyjson_obj_get(metadata_split, "splitWeight");
    const auto inner_value = yyjson_obj_get(connector_split, "splitWeight");
    const bool has_outer = outer_value && !yyjson_is_null(outer_value);
    const bool has_inner = inner_value && !yyjson_is_null(inner_value);
    if (has_outer && has_inner) {
        const auto outer = parse_split_weight_value(outer_value);
        const auto inner = parse_split_weight_value(inner_value);
        if (outer != inner) {
            throw std::invalid_argument("Conflicting Trino splitWeight values");
        }
        return outer;
    }
    if (has_outer) {
        return parse_split_weight_value(outer_value);
    }
    if (has_inner) {
        return parse_split_weight_value(inner_value);
    }
    return standard_split_weight;
}

// 解码 Iceberg 物理 split，校验 catalog、planNode、文件边界、分区值和 position delete 预算。
// 返回值持有路径、删除文件和分区块的独立字符串存储；yyjson 文档可在本函数返回后释放。
// 这里只验证线协议形状和 split 自身边界，文件是否位于 warehouse、大小是否匹配由 Task 授权层复核。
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
    return {uint_field(scheduled, "sequenceId"), split_weight(split, input), std::move(file)};
}

// 解码 Direct Exchange split，把上游 location 中的协议、主机和端口转换为 Worker 出站连接参数。
// 这里只做协议形状和 IPv4/端口/buffer 校验；实际连接前还必须经过 TrinoNode 的 peer 白名单和 TLS 配置校验。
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
    return {uint_field(scheduled, "sequenceId"), split_weight(split, input), std::string(producer),
            port, buffer, host, tls};
}

}

// 把一份 TaskUpdateRequest JSON 解码为 Task 自有值对象。
// JSON 文档和其中的字符串视图只在本调用内有效；Fragment 会重新序列化并复制，split 字段也全部
// 转为 C++ 存储。调用方可以在函数返回后释放 HTTP body，Task 构造和后续更新仍可使用结果。
TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id, bool static_s3)
{
    // JSON 视图只在本次解码期间有效。fragment 会复制为自有字符串，split 字段也全部转成 C++ 值。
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
    // Trino 484 的本地 Iceberg FileIO 也会发送一个凭据对象，其中 storageCredentials 为空。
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
        // static_s3 表示部署已提供对象存储身份。非静态模式拒绝 FileIO 属性，避免把
        // Coordinator 下发的临时凭据或端点隐式带入本地读取路径。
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

// 解码 TaskUpdate 的 outputIds 并形成输出缓冲合同。
// 非广播布局必须一次给出从 0 开始的连续、最终封口分区；广播布局允许消费者编号不连续，
// 但每个消费者的初始值必须为 0。该结果交给 ScanTask 与已绑定 Fragment 的分区方案交叉校验。
OutputBuffers decode_output_buffers(std::string_view json)
{
    // 输出缓冲描述必须是完整、封口且编号连续的 pipelined layout；广播允许按消费者配置。
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(json.data(), json.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!doc) {
        throw std::invalid_argument("Invalid Trino TaskUpdate JSON");
    }
    const auto output = property(yyjson_doc_get_root(doc.get()), "outputIds");
    const auto buffers = property(output, "buffers");
    const auto type = string_field(output, "type");
    const bool broadcast = type == "BROADCAST";
    const auto finalized = property(output, "noMoreBufferIds");
    if (string_field(output, "@type") != "pipelined" || !yyjson_is_obj(buffers) || !yyjson_is_bool(finalized) ||
        (type != "PARTITIONED" && type != "ARBITRARY" && !broadcast)) {
        throw std::invalid_argument("Invalid Trino pipelined output buffers");
    }
    OutputBuffers result{broadcast ? OutputBuffers::Type::broadcast : type == "ARBITRARY"
        ? OutputBuffers::Type::arbitrary : OutputBuffers::Type::partitioned, uint_field(output, "version"),
        yyjson_is_true(finalized), {}};
    std::size_t index, count;
    yyjson_val *key, *value;
    yyjson_obj_foreach(buffers, index, count, key, value) {
        const auto id = value_string(key, "output buffer ID");
        std::uint32_t partition;
        const auto parsed = std::from_chars(id.data(), id.data() + id.size(), partition);
        if (parsed.ec != std::errc{} || parsed.ptr != id.data() + id.size() || partition >= max_output_partitions ||
            id != std::to_string(partition) || result.consumers.test(partition) ||
            !yyjson_is_uint(value) || yyjson_get_uint(value) != (broadcast ? 0 : partition)) {
            throw std::invalid_argument("Invalid Trino output buffer ID or partition");
        }
        result.consumers.set(partition);
    }
    if (!broadcast && (!result.finalized || result.consumers.none() || result.consumers.to_ullong() !=
        ((UINT64_C(1) << result.consumers.count()) - 1))) {
        throw std::invalid_argument("Expected finalized contiguous Trino output buffers");
    }
    return result;
}

// 从 Session 的 query_max_memory_per_node 和 resource_overcommit 计算本节点 Exchange 页额度。
// 没有 Session 覆盖时沿用注册侧节点额度；普通覆盖只能下调，显式 overcommit 才允许使用节点容量。
// 单位解析失败继续作为请求合同错误向上传播，不能回退成未受限内存。
std::uint64_t decode_query_memory_limit(std::string_view json, std::uint64_t node_limit, std::uint64_t node_capacity)
{
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(json.data(), json.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!doc) throw std::invalid_argument("Invalid Trino TaskUpdate JSON");
    const auto session = yyjson_obj_get(yyjson_doc_get_root(doc.get()), "session");
    if (!session) return node_limit;
    const auto properties = yyjson_obj_get(session, "systemProperties");
    if (!yyjson_is_obj(properties)) throw std::invalid_argument("Expected Trino session systemProperties");
    const auto override = yyjson_obj_get(properties, "query_max_memory_per_node");
    const auto limit = override ? std::min(node_limit, data_size(value_string(override, "query_max_memory_per_node")))
                                : node_limit;
    const auto overcommit = yyjson_obj_get(properties, "resource_overcommit");
    if (overcommit) {
        const auto value = value_string(overcommit, "resource_overcommit");
        constexpr std::string_view enabled = "true";
        if (std::equal(value.begin(), value.end(), enabled.begin(), enabled.end(),
                       [](char actual, char expected) { return (actual | 0x20) == expected; })) {
            return node_capacity;
        }
    }
    return limit;
}

}
