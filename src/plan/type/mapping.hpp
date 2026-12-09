#pragma once

#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

namespace xduckdb::plan::detail {

// 解析用于扫描的逻辑类型。返回值中的 Iceberg 字段 ID 由表扫描绑定补齐。
iceberg::ColumnProjection scan_type(std::string_view type);

// 返回 Trino Page 使用的物理 Block。例如 INTEGER 和 DATE 使用同一种 Block。
protocol::BlockType block_type(std::string_view type);

// 解码 count 个值，并校验结果宽度与 Trino 声明的数值逻辑类型一致。
protocol::ProjectionColumn numeric_block(std::string_view type, std::string_view data, std::size_t count);

}
