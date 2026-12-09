#pragma once

#include "protocol/json_fields.hpp"

#include <vector>

namespace xduckdb::plan::detail {

using protocol::json::yyjson_val;

// name 和 type 引用当前 Fragment JSON，作用域限于绑定阶段。
struct ScanSymbol {
    std::string_view name;
    std::string_view type;
    bool operator==(const ScanSymbol& other) const { return name == other.name && type == other.type; }
};

ScanSymbol read_symbol(yyjson_val* node);
std::string symbol_key(ScanSymbol symbol);
std::vector<ScanSymbol> scan_symbols(yyjson_val* object, const char* key, bool allow_empty = false);

// 要求输入布局中有且仅有一个同名且同类型的 symbol。
std::size_t numeric_channel(const std::vector<ScanSymbol>& inputs, ScanSymbol reference);
std::string_view bigint_symbol(yyjson_val* value);
std::vector<std::string_view> bigint_symbols(yyjson_val* object, const char* key);
std::size_t channel_of(const std::vector<std::string_view>& layout, std::string_view symbol);

}
