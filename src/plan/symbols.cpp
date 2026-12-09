#include "plan/symbols.hpp"

#include "plan/type/mapping.hpp"
#include "protocol/task_update.hpp"

#include <algorithm>

namespace xduckdb::plan::detail {

using namespace protocol::json;
using protocol::max_bigint_channels;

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

std::vector<ScanSymbol> scan_symbols(yyjson_val* object, const char* key, bool allow_empty)
{
    const auto values = array_field(object, key);
    const auto size = yyjson_arr_size(values);
    if ((!allow_empty && size == 0) || size > max_bigint_channels) {
        throw std::invalid_argument("Trino projection exceeds the supported channel count");
    }
    std::vector<ScanSymbol> symbols;
    for (std::size_t index = 0; index < size; ++index) {
        const auto symbol = yyjson_arr_get(values, index);
        const auto name = string_field(symbol, "name");
        const auto type = string_field(symbol, "type");
        if (name.empty()) {
            throw std::invalid_argument("Expected a named Trino scan symbol");
        }
        if (type != "varbinary" && type != "boolean") {
            scan_type(type);
        }
        symbols.push_back({name, type});
    }
    return symbols;
}

std::size_t channel_of(const std::vector<std::string_view>& layout, std::string_view symbol)
{
    const auto channel = std::find(layout.begin(), layout.end(), symbol);
    if (channel == layout.end() || std::count(layout.begin(), layout.end(), symbol) != 1) {
        throw std::invalid_argument("Trino symbol must bind to exactly one channel");
    }
    return std::distance(layout.begin(), channel);
}

std::string symbol_key(ScanSymbol symbol)
{
    return std::to_string(symbol.type.size()) + "|" + std::string(symbol.type) + "|" + std::string(symbol.name);
}

ScanSymbol read_symbol(yyjson_val* node)
{
    return {string_field(node, "name"), string_field(node, "type")};
}

std::size_t numeric_channel(const std::vector<ScanSymbol>& inputs, ScanSymbol reference)
{
    const auto position = std::find(inputs.begin(), inputs.end(), reference);
    if (position == inputs.end() || std::count(inputs.begin(), inputs.end(), reference) != 1) {
        throw std::invalid_argument("Numeric expression does not bind to one input channel");
    }
    return position - inputs.begin();
}

}
