#pragma once

#include "yyjson.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace xduckdb::protocol::json {

using duckdb_yyjson::yyjson_val;

// 读取必填 JSON 对象字段。
//
// object 必须是非空 JSON 对象，key 必须存在。返回值仍归 yyjson document 所有，
// 调用方只能在 document 存活期间读取。缺失字段抛出 invalid_argument，由 HTTP 或
// Fragment 边界转换成 400 或稳定的 Task 失败。
inline yyjson_val* property(yyjson_val* object, const char* key)
{
    const auto value = yyjson_obj_get(object, key);
    if (!value) {
        throw std::invalid_argument(std::string("Missing Trino field: ") + key);
    }
    return value;
}

// 读取字符串字段并返回 yyjson 内存中的 string_view。
//
// 返回视图不拥有字符存储，生命周期跟随 JSON document；调用方不得跨 decode_* 调用保存。
// 字段存在但不是字符串时抛出 invalid_argument。
inline std::string_view value_string(yyjson_val* value, const char* key)
{
    const auto string = yyjson_get_str(value);
    if (!string) {
        throw std::invalid_argument(std::string("Expected a Trino string: ") + key);
    }
    return {string, yyjson_get_len(value)};
}

// 读取必填字符串字段。
//
// 返回的 string_view 不拥有字符存储，生命周期跟随 JSON document；调用方必须在
// document 存活期间消费或复制，不能跨 decode_* 调用保存。
inline std::string_view string_field(yyjson_val* object, const char* key)
{
    return value_string(property(object, key), key);
}

// 读取必填非负整数字段，并拒绝超出 int64 的 Trino 长度或 token。
//
// yyjson 无符号值也必须能安全表示为 int64，避免后续长度、token 或容量计算发生溢出。
inline std::uint64_t uint_field(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_uint(value) || yyjson_get_uint(value) > INT64_MAX) {
        throw std::invalid_argument(std::string("Expected a nonnegative Trino long: ") + key);
    }
    return yyjson_get_uint(value);
}

// 要求字段存在且为空对象，用于显式拒绝当前版本不支持的非空协议扩展。
inline void require_empty_object(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_obj(value) || yyjson_obj_size(value) != 0) {
        throw std::invalid_argument(std::string("Unsupported Trino field: ") + key);
    }
}

// 判断字段存在且不是 JSON null。
//
// 该函数只做结构判断，不验证字段类型；调用方随后仍需使用对应 typed accessor 校验。
inline bool present(yyjson_val* object, const char* key)
{
    const auto value = yyjson_obj_get(object, key);
    return value && !yyjson_is_null(value);
}

// 读取必填数组字段。
//
// 返回的 yyjson_val* 仍归 JSON document 所有，调用方不得释放或修改；字段缺失或
// 类型不是数组时抛出 invalid_argument。
inline yyjson_val* array_field(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_arr(value)) {
        throw std::invalid_argument(std::string("Expected a Trino array: ") + key);
    }
    return value;
}

// 读取必须恰好包含一个元素的数组并返回该元素。
//
// 空数组或多元素数组都属于协议合同错误；返回的元素仍归 yyjson document 所有。
inline yyjson_val* only_element(yyjson_val* object, const char* key)
{
    const auto array = array_field(object, key);
    if (yyjson_arr_size(array) != 1) {
        throw std::invalid_argument(std::string("Expected one entry in Trino field: ") + key);
    }
    return yyjson_arr_get_first(array);
}

}
