#pragma once

#include "engine/temporary_table.hpp"

namespace xduckdb::engine {

// 一个连接上的单一流式查询。连接由调用方持有并且必须晚于 pipeline 销毁。
// 同一 pipeline 的 step 和 output 由 Task 执行者串行调用。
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

    // 每次最多推进一个 DuckDB Task。waiting 让调用方暂时交还执行槽，执行错误通过异常返回。
    Status step();

    // 仅在 step 返回 output 后调用。变长列可能引用当前 chunk，必须在下次 step 或销毁前消费。
    iceberg::ProjectedRows output(const std::vector<protocol::BlockType>& layout) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
