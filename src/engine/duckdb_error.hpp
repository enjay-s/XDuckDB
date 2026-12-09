#pragma once

#include "duckdb.h"

#include <string_view>

namespace xduckdb::engine {

void check_duckdb_resource_error(duckdb_error_type type, const char* error, std::string_view phase);
void check_duckdb_prepare_resource_error(duckdb_prepared_statement statement, std::string_view phase);

}
