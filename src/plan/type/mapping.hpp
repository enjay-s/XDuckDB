#pragma once

#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

namespace xduckdb::plan::detail {

// 解析用于 Iceberg 扫描的逻辑类型和物理表示。返回值中的字段 ID 由表扫描绑定补齐。
iceberg::ColumnProjection scan_type(std::string_view type);

// 返回 Trino Page 使用的物理 Block。例如 INTEGER 和 DATE 使用同一种 Block。
protocol::BlockType block_type(std::string_view type);

// 解码 count 个固定宽度数值，并校验结果宽度、NULL 和 Trino 逻辑类型一致。
protocol::ProjectionColumn numeric_block(std::string_view type, std::string_view data, std::size_t count);

}
