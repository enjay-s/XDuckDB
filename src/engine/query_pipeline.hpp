#pragma once

#include "engine/temporary_table.hpp"

namespace xduckdb::engine {

// 一个连接上的单一流式查询。连接由调用方持有并且必须晚于 pipeline 销毁。
// 同一 pipeline 的 step 和 output 由 Task 执行者串行调用。
class QueryPipeline {
public:
    // running/output/finished 表示已取得可消费结果；waiting 表示需要等待远端输入或执行槽。
    enum class Status { running, waiting, output, finished };
    enum class Planning { default_optimization, preserve_join_order };

    // 接管已 prepare 的 DuckDB statement；statement 句柄由包装对象负责销毁。
    explicit QueryPipeline(duckdb_prepared_statement statement);
    // 在指定连接上准备并提交 SQL。连接必须由调用方保持有效且串行使用。
    QueryPipeline(duckdb_connection connection, const std::string& sql,
                  Planning planning = Planning::default_optimization);
    ~QueryPipeline();
    QueryPipeline(const QueryPipeline&) = delete;
    QueryPipeline& operator=(const QueryPipeline&) = delete;

    // 每次最多推进一个 DuckDB Task。waiting 让调用方暂时交还执行槽；资源和协议错误通过异常返回。
    Status step();

    // 仅在 step 返回 output 后调用。返回的字符串视图可能引用当前 chunk，必须在下次 step 或销毁前消费。
    iceberg::ProjectedRows output(const std::vector<protocol::BlockType>& layout) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
