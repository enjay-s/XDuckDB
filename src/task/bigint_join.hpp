#pragma once

#include "iceberg/parquet_scan.hpp"
#include "engine/query_pipeline.hpp"
#include "engine/remote_page_stream.hpp"
#include "plan/fragment.hpp"

#include <memory>

struct _duckdb_connection;

namespace xduckdb::task {

constexpr std::uint64_t unique_row_id_limit = std::uint64_t{1} << 40;

// 每个 Join Task 有独立 DuckDB 连接和两张临时输入表。
class BigintJoin {
public:
    // 在 Task 拥有的 DuckDB 连接上创建 Join 状态；connection 必须在对象生命周期内有效。
    BigintJoin(_duckdb_connection* connection, const plan::BigintJoinPlan& plan);
    // 释放 Join 临时表和 pipeline 状态；调用方必须先消费完 next() 返回的变长视图。
    // connection 仍由 ScanTask 或其连接 owner 释放，本对象不负责关闭连接。
    ~BigintJoin();
    // 向指定侧追加一个投影页；left 区分左输入和右输入。page 在调用返回后可释放，
    // 广播侧可能被复制到临时表，内部不会保留调用方的 Page 内存。
    void append(bool left, const protocol::ProjectionPage& page);
    // 推进并取出一批 Join 结果；VARCHAR 视图引用当前 DuckDB chunk，
    // 调用方必须在下一次 next() 前完成编码或复制。
    std::optional<iceberg::ProjectedRows> next();

private:
    struct State;
    std::unique_ptr<State> state_;
};

struct JoinPipelinePlan {
    // Join pipeline 的 SQL、来源通道、输出布局和可选聚合下推标记。
    // SQL 和来源通道由绑定层生成，plan_ 在 JoinPipeline 生命周期内保持有效。
    std::string sql;
    std::vector<plan::JoinInput> sources;
    std::vector<protocol::BlockType> output;
    bool aggregate_input = false;
    bool partial_aggregation = false;
    std::size_t aggregations = 0;
    bool materialize_broadcasts = false;
    // 本地 PARTIAL 分组前可安全预过滤的 Parquet 列，键集来自第二个输入的完整广播。
    std::optional<std::size_t> probe_key;

    bool materializes(std::size_t channel) const { return materialize_broadcasts && sources.at(channel).broadcast; }
    // 返回同一 Task 连接内唯一的广播临时表名；channel 来自已绑定来源，不接受外部 SQL 标识符。
    static std::string broadcast_table_name(std::size_t channel);
    // 将已解码的 BigintScanPlan 绑定为自包含 SQL、来源通道和输出布局。
    // plan 只在调用期间读取，返回值复制所需布局和通道；不支持的 Join/聚合形态或布局越界返回 nullopt。
    // unique_id_base 只用于生成去重投影中的稳定唯一 ID；partial/final 标记必须与 Fragment 阶段一致。
    // 该函数不执行 SQL、不创建连接或 RemoteSource，也不抛绑定异常；调用方负责把 nullopt 分流为计划拒绝。
    static std::optional<JoinPipelinePlan> bind(const plan::BigintScanPlan& plan, bool partial_aggregation = false,
                                               std::int64_t unique_id_base = 0, bool final_aggregation = false);
};

// 多条 RemoteSource 输入与一条 DuckDB Join SQL 的组合执行器。
// 调用方必须串行推进 step/output，并在下次推进前消费输出中的字符串视图。
class JoinPipeline {
public:
    // 按绑定计划创建多路 RemoteSource 和一条 DuckDB Join 查询。
    JoinPipeline(duckdb_connection connection, const JoinPipelinePlan& plan);

    // 返回指定来源的页流，供 Task 取页线程写入 HTTP 响应。
    engine::RemotePageStream& source(std::size_t channel) { return *sources_.at(channel); }
    // 任一来源等待 DuckDB 输入时，pipeline 也应返回等待状态。
    bool waiting() const;
    // 所有来源当前持有的 HTTP 响应体字节总和。
    std::size_t retained_page_bytes() const;
    // 汇总各来源的帧、解码和展开计时。
    engine::RemotePageWork input_work() const;
    // 推进 Join 查询；调用方持有 Task 串行执行权，返回等待时不得推进输出游标。
    engine::QueryPipeline::Status step() { return pipeline_->step(); }
    // 读取 Join 输出批次；变长视图引用当前 DuckDB chunk，须在下一次推进前消费或复制。
    iceberg::ProjectedRows output() const { return pipeline_->output(plan_.output); }

private:
    const JoinPipelinePlan& plan_;
    std::vector<std::unique_ptr<engine::RemotePageStream>> sources_;
    std::optional<engine::QueryPipeline> pipeline_;
};

}
