#pragma once

#include "engine/temporary_table.hpp"

namespace xduckdb::engine {

// 一个连接上的单一流式查询。连接由调用方持有并且必须晚于 pipeline 销毁。
// 同一 pipeline 的 step 和 output 由 Task 执行者串行调用。
class QueryPipeline {
public:
    // running/output/finished 表示已取得可消费结果；waiting 表示需要等待远端输入或执行槽。
    enum class Status { running, waiting, output, finished };
    // 选择 DuckDB 优化策略；保留 Join 顺序用于对物理顺序敏感的专用管线。
    enum class Planning { default_optimization, preserve_join_order };

    // 接管已 prepare 的 DuckDB statement；statement 句柄由包装对象负责销毁。
    // 调用方不得在 pipeline 存活期间关闭或复用同一连接上的冲突查询状态。
    explicit QueryPipeline(duckdb_prepared_statement statement);
    // 在指定连接上准备并提交 SQL。连接必须由调用方保持有效且串行使用。
    QueryPipeline(duckdb_connection connection, const std::string& sql,
                  Planning planning = Planning::default_optimization);
    ~QueryPipeline();
    QueryPipeline(const QueryPipeline&) = delete;
    QueryPipeline& operator=(const QueryPipeline&) = delete;

    // 每次最多推进一个 DuckDB Task。waiting 表示输入或执行槽暂不可用，调用方应稍后重试，
    // 不能把 waiting 当作完成。资源、协议或执行错误通过异常返回，由 Task 统一分类和终态化。
    Status step();

    // 仅在 step 返回 output 后调用。返回行中的字符串视图可能引用当前 DuckDB chunk，
    // 必须在下次 step、销毁 pipeline 或 chunk 被回收前消费。
    iceberg::ProjectedRows output(const std::vector<protocol::BlockType>& layout) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
