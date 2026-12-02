#include "protocol/task_update.hpp"

#include "yyjson.hpp"

#include <cstdlib>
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

IcebergSplit read_split(yyjson_val* scheduled, std::string_view node, std::string_view catalog)
{
    const auto split = property(scheduled, "split");
    const auto handle = string_field(split, "catalogHandle");
    if (handle != catalog || string_field(scheduled, "planNodeId") != node) {
        throw std::invalid_argument("Split catalog or plan node differs from the task assignment");
    }
    const auto input = property(split, "connectorSplit");
    if (string_field(input, "fileFormat") != "PARQUET" ||
        yyjson_arr_size(array_field(input, "deletes")) != 0 ||
        yyjson_arr_size(array_field(input, "partitionValues")) != 0 ||
        present(input, "fileFirstRowId") || present(input, "parquetFileDecryptionData")) {
        throw std::invalid_argument("Expected an unpartitioned v2 Iceberg Parquet split without deletes or encryption");
    }
    iceberg::Split file{std::string(string_field(input, "path")), uint_field(input, "start"),
                        uint_field(input, "length"), uint_field(input, "fileSize")};
    if (file.path.empty() || file.start > file.file_size || file.length > file.file_size - file.start) {
        throw std::invalid_argument("Invalid Iceberg split bounds");
    }
    return {uint_field(scheduled, "sequenceId"), std::move(file)};
}

}

TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id)
{
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(json.data(), json.size(), YYJSON_READ_NOFLAG), yyjson_doc_free);
    if (!doc || catalog_id.empty()) {
        throw std::invalid_argument("Invalid Trino TaskUpdate JSON or Iceberg catalog");
    }
    const auto root = yyjson_doc_get_root(doc.get());
    require_empty_object(root, "extraCredentials");
    // 484 新增。凭据需要独立的安全传递和生命周期实现。
    require_empty_object(root, "tableCredentials");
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
            source.splits.push_back(read_split(split, source.plan_node, catalog_id));
        }
        result.assignments.push_back(std::move(source));
    }
    return result;
}

}
