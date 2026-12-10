#pragma once

#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

namespace xduckdb::plan::detail {

// 把 Trino/Iceberg 共用的逻辑类型解析为内部扫描类型。
// 返回值拥有全部字段，不引用输入 string_view；未知类型、非法 DECIMAL 精度或刻度抛 invalid_argument。
iceberg::ColumnProjection scan_type(std::string_view type);

// 返回 Trino Page 使用的物理 Block。例如 INTEGER 和 DATE 使用同一种 INT_ARRAY，
// 但逻辑语义仍由 scan_type() 和计划表达式保留；未知类型抛 invalid_argument。
protocol::BlockType block_type(std::string_view type);

// 解码 count 个固定宽度数值 Block，并校验物理变体、宽度、NULL 和 Trino 逻辑类型一致。
// 输入视图只在调用期间使用；返回的整数列拥有数据，VARCHAR 不经过此函数。
protocol::ProjectionColumn numeric_block(std::string_view type, std::string_view data, std::size_t count);

}
