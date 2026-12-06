#pragma once

#include "iceberg/projection.hpp"
#include "protocol/bigint_page.hpp"

namespace xduckdb::plan::detail {

iceberg::ColumnProjection scan_type(std::string_view type);
protocol::BlockType block_type(std::string_view type);
protocol::ProjectionColumn numeric_block(std::string_view type, std::string_view data, std::size_t count);

}
