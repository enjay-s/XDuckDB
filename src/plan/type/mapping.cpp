// Trino 类型字符串、Iceberg 逻辑类型和 Trino Page Block 之间的映射合同。
// 映射只做静态类型判断，实际数值编解码由 protocol Page 层负责。

#include "plan/type/mapping.hpp"

#include <charconv>
#include <stdexcept>

namespace xduckdb::plan::detail {

using namespace protocol;

// 解析 Trino/Iceberg 共用的标量类型，DECIMAL 同时保留精度和刻度。
// 精度范围为 1..38 且 scale 不得超过 precision；非法字符串抛错，不使用默认类型静默降级。
iceberg::ColumnProjection scan_type(std::string_view type)
{
    using iceberg::ColumnType;
    if (type == "bigint") return {0, ColumnType::bigint};
    if (type == "varchar") return {0, ColumnType::varchar};
    if (type == "integer") return {0, ColumnType::integer};
    if (type == "date") return {0, ColumnType::date};
    if (type == "boolean") return {0, ColumnType::boolean};
    constexpr std::string_view prefix = "decimal(";
    if (type.size() > prefix.size() && type.substr(0, prefix.size()) == prefix && type.back() == ')') {
        const auto comma = type.find(',', prefix.size());
        if (comma != std::string_view::npos) {
            unsigned precision = 0, scale = 0;
            const auto width = std::from_chars(type.data() + prefix.size(), type.data() + comma, precision);
            const auto fraction = std::from_chars(type.data() + comma + 1, type.data() + type.size() - 1, scale);
            if (width.ec == std::errc{} && width.ptr == type.data() + comma &&
                fraction.ec == std::errc{} && fraction.ptr == type.data() + type.size() - 1 &&
                precision >= 1 && precision <= 38 && scale <= precision) {
                return {0, ColumnType::decimal, false, static_cast<std::uint8_t>(precision),
                        static_cast<std::uint8_t>(scale)};
            }
        }
    }
    throw std::invalid_argument("Unsupported Trino scan type: " + std::string(type));
}

// 选择 Page 物理 Block；DECIMAL <=18 使用 BIGINT，更大精度使用 Int128。
// 该映射必须与 Trino Page serializer 和执行器的数值解释保持一致。
BlockType block_type(std::string_view type)
{
    if (type == "varbinary") return BlockType::variable_width;
    const auto column = scan_type(type);
    using iceberg::ColumnType;
    switch (column.type) {
        case ColumnType::bigint: return BlockType::long_array;
        case ColumnType::varchar: return BlockType::variable_width;
        case ColumnType::integer:
        case ColumnType::date: return BlockType::int_array;
        case ColumnType::decimal: return column.precision <= 18 ? BlockType::long_array : BlockType::int128_array;
        case ColumnType::boolean: return BlockType::bit_array;
    }
    throw std::invalid_argument("Unsupported Trino Block type");
}

// 校验线上数值 Block 的物理变体与声明类型一致，防止错误 Block 被解释成错误值。
// count 是调用方根据计划列和批次长度确定的元素数；解码层负责实际宽度和 NULL 位图校验。
ProjectionColumn numeric_block(std::string_view type, std::string_view data, std::size_t count)
{
    const auto projection = scan_type(type);
    auto block = decode_numeric_block(data, count);
    using iceberg::ColumnType;
    const bool valid = [&] {
        switch (projection.type) {
            case ColumnType::date:
            case ColumnType::integer: return std::holds_alternative<Int32Column>(block);
            case ColumnType::bigint: return std::holds_alternative<BigintColumn>(block);
            case ColumnType::decimal: return projection.precision <= 18
                ? std::holds_alternative<BigintColumn>(block) : std::holds_alternative<Int128Column>(block);
            case ColumnType::boolean: return std::holds_alternative<BooleanColumn>(block);
            case ColumnType::varchar: return false;
        }
        return false;
    }();
    if (!valid) {
        throw std::invalid_argument("Trino numeric Block differs from its declared type");
    }
    return block;
}

}
