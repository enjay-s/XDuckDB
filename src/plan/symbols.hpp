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

// 从 Trino symbol JSON 读取名称和逻辑类型；字段缺失或类型非法时抛出绑定错误。
ScanSymbol read_symbol(yyjson_val* node);
// 生成 JSON assignment 使用的 symbol key，保留 Trino 原始名称编码。
std::string symbol_key(ScanSymbol symbol);
// 读取对象中的 symbol 数组并保持 Fragment 顺序；allow_empty 控制空布局是否合法。
std::vector<ScanSymbol> scan_symbols(yyjson_val* object, const char* key, bool allow_empty = false);

// 要求输入布局中有且仅有一个同名且同类型的 symbol。
// 重复 symbol、类型变化或缺失都属于计划绑定错误，不能按位置猜测。
std::size_t numeric_channel(const std::vector<ScanSymbol>& inputs, ScanSymbol reference);
// 读取单个 BIGINT symbol，用于历史扫描和聚合路径。
std::string_view bigint_symbol(yyjson_val* value);
// 按 JSON 数组顺序读取 BIGINT symbol 名称。
std::vector<std::string_view> bigint_symbols(yyjson_val* object, const char* key);
// 在字符串布局中查找通道；调用方需确保目标符号存在。
std::size_t channel_of(const std::vector<std::string_view>& layout, std::string_view symbol);

}
