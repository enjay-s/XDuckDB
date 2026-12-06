#pragma once

#include "engine/temporary_table.hpp"

namespace xduckdb::engine {

// 一个连接上的单一流式查询。每次 step 最多推进一个 DuckDB Task。
class QueryPipeline {
public:
    enum class Status { running, waiting, output, finished };
    enum class Planning { default_optimization, preserve_join_order };

    explicit QueryPipeline(duckdb_prepared_statement statement);
    QueryPipeline(duckdb_connection connection, const std::string& sql,
                  Planning planning = Planning::default_optimization);
    ~QueryPipeline();
    QueryPipeline(const QueryPipeline&) = delete;
    QueryPipeline& operator=(const QueryPipeline&) = delete;

    Status step();
    iceberg::ProjectedRows output(const std::vector<protocol::BlockType>& layout) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
