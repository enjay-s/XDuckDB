#pragma once

#include "yyjson.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace xduckdb::protocol::json {

using duckdb_yyjson::yyjson_val;

inline yyjson_val* property(yyjson_val* object, const char* key)
{
    const auto value = yyjson_obj_get(object, key);
    if (!value) {
        throw std::invalid_argument(std::string("Missing Trino field: ") + key);
    }
    return value;
}

inline std::string_view value_string(yyjson_val* value, const char* key)
{
    const auto string = yyjson_get_str(value);
    if (!string) {
        throw std::invalid_argument(std::string("Expected a Trino string: ") + key);
    }
    return {string, yyjson_get_len(value)};
}

inline std::string_view string_field(yyjson_val* object, const char* key)
{
    return value_string(property(object, key), key);
}

inline std::uint64_t uint_field(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_uint(value) || yyjson_get_uint(value) > INT64_MAX) {
        throw std::invalid_argument(std::string("Expected a nonnegative Trino long: ") + key);
    }
    return yyjson_get_uint(value);
}

inline void require_empty_object(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_obj(value) || yyjson_obj_size(value) != 0) {
        throw std::invalid_argument(std::string("Unsupported Trino field: ") + key);
    }
}

inline bool present(yyjson_val* object, const char* key)
{
    const auto value = yyjson_obj_get(object, key);
    return value && !yyjson_is_null(value);
}

inline yyjson_val* array_field(yyjson_val* object, const char* key)
{
    const auto value = property(object, key);
    if (!yyjson_is_arr(value)) {
        throw std::invalid_argument(std::string("Expected a Trino array: ") + key);
    }
    return value;
}

inline yyjson_val* only_element(yyjson_val* object, const char* key)
{
    const auto array = array_field(object, key);
    if (yyjson_arr_size(array) != 1) {
        throw std::invalid_argument(std::string("Expected one entry in Trino field: ") + key);
    }
    return yyjson_arr_get_first(array);
}

}
