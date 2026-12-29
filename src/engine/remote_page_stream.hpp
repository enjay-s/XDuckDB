#pragma once

#include "engine/query_pipeline.hpp"

#include <algorithm>
#include <bitset>
#include <chrono>
#include <functional>
#include <optional>

namespace xduckdb::engine {

// 每路广播独立收集非空键。调用方串行追加，超限后永久放弃，只有输入封口后才可使用结果。
class BroadcastKeys {
public:
    // 追加已解码页中的 BIGINT 列，按整页预算判断，避免截断后误用部分键。
    void append(const protocol::BigintColumn& column);
    // 空向量表示未遇到非空键，空 optional 表示已超限。
    const std::optional<std::vector<std::int64_t>>& values() const { return values_; }

private:
    std::optional<std::vector<std::int64_t>> values_{std::in_place};
};

// 流式广播超出精确键集时，用有界位图排除确定不匹配的行。哈希冲突由原 INNER JOIN 复核。
class BroadcastMask {
public:
    // 每个输入最多接收 65536 行。超限时调用方丢弃整个位图。
    bool append(const protocol::BigintColumn& column);
    // 广播封口后按键列原地筛选，所有列使用相同的行下标。
    void filter(iceberg::ProjectedRows& rows, std::size_t channel) const;

private:
    static constexpr unsigned bits = 18;
    static std::size_t index(std::int64_t key);
    std::bitset<1U << bits> entries_;
    std::size_t remaining_ = 65536;
};

// 单个远端输入通道的帧切分、解码、chunk 展开和行数统计，用于诊断而不是资源计费。
struct RemotePageWork {
    std::chrono::nanoseconds framing{0};
    std::chrono::nanoseconds decode{0};
    std::chrono::nanoseconds chunk{0};
    std::uint64_t pages = 0;
    std::uint64_t rows = 0;
    // 同一路输入同时挂起的 PipelineTask 峰值，不等同于 CPU 占用。
    std::size_t peak_waiters = 0;
    // 同一通道已领取、尚未写完 DataChunk 的读取者峰值。
    std::size_t peak_readers = 0;

    RemotePageWork& operator+=(const RemotePageWork& other)
    {
        framing += other.framing;
        decode += other.decode;
        chunk += other.chunk;
        pages += other.pages;
        rows += other.rows;
        peak_waiters = std::max(peak_waiters, other.peak_waiters);
        peak_readers = std::max(peak_readers, other.peak_readers);
        return *this;
    }
};

// 每个计划输入独立等待。ScanTask 持有 split、取页与重试状态。
class RemotePageStream {
public:
    // State 保存响应体、字符串视图、帧状态和 DuckDB 唤醒回调，具体实现隔离在 cpp。
    struct State;
    static constexpr auto function_name = "xduckdb_remote_pages";

    // 在连接上注册 RemoteSource 表函数；同一连接只能注册一次。
    static void register_function(duckdb_connection connection);

    // 创建命名输入通道并登记到 DuckDB 连接状态。
    // layout 是远端 Trino Page 的物理 Block 顺序，channel 区分同一 Fragment 的多路输入。
    // parallel 只用于允许乱序的算子。每批数据在锁内分配给一个读取者，后续计算可并行。
    // 通道名称由 channel 决定，析构时会先从连接状态注销，再释放共享状态和响应体。
    // 同一连接上的 register_function 和对象构造必须先于 DuckDB pipeline 创建；
    // push()/finish() 可由取页线程调用，但 push 新 body 与 DuckDB step 的状态切换由 State 锁协调。
    RemotePageStream(duckdb_connection connection, std::vector<protocol::BlockType> layout, std::size_t channel = 0,
                     bool parallel = false, std::optional<std::size_t> broadcast_key = {});
    // 只在所有生产者结束且页已读完后发布完整的小广播键集。未就绪和超限均返回空 optional。
    std::optional<std::vector<std::int64_t>> completed_broadcast_keys() const;
    // 仅当精确集合超限且广播全部读完时返回只读位图。
    std::shared_ptr<const BroadcastMask> completed_broadcast_mask() const;
    // 键集仍有可能收齐时，调度器可在打开本地文件前先推进一次广播。
    bool collecting_broadcast_keys() const;
    // 从 DuckDB 连接状态移除通道并释放当前响应体；不得在 DuckDB 执行该通道时析构。
    ~RemotePageStream();
    RemotePageStream(const RemotePageStream&) = delete;
    RemotePageStream& operator=(const RemotePageStream&) = delete;

    // DuckDB 输入暂空并已登记唤醒回调时返回 true。
    bool waiting() const;
    // 下一次 DuckDB 请求输入时在通道锁外通知调度器。已挂起时立即通知，新登记覆盖旧登记。
    // 回调可能在 DuckDB 线程执行，只能通知队列，不能获取 Task 锁或推进查询。
    void wake_on_input(std::function<void()> wake);
    // 返回当前仍被通道持有的 HTTP 响应体字节数，用于节点 Exchange 记账。
    std::size_t retained_page_bytes() const;
    // 返回累计处理计时和页数，调用方可将其写入 Task timing。
    RemotePageWork work() const;
    // 接管 Trino 响应体，校验页数并唤醒 DuckDB。
    // projection 为空时使用默认 ProjectionPage 解码；指针由 Task 计划持有并须存活到处理完成。
    // body 按值移入 State，调用方返回后不得再修改；page_count 必须与 body 的多页 framing 一致。
    void push(std::string body, std::uint64_t page_count, const protocol::PageProjection* projection = nullptr);
    // 注入本地 Iceberg 批次。rows 中的字符串视图由调用方保留，直到本通道再次进入
    // waiting、push 下一批或对象销毁；不得在 DuckDB 仍可能读取时释放底层扫描缓冲。
    void push(iceberg::ProjectedRows rows);
    // 所有上游结束后封闭输入并写入 EOS，唤醒仍在等待的 DuckDB 算子。
    void finish();

private:
    duckdb_connection connection_;
    std::string key_;
    std::shared_ptr<State> state_;
};

// 将一个远端输入通道绑定到一条 DuckDB SQL。无序输入可由多个 PipelineTask 分批读取。
// input 的响应体由 RemotePageStream 持有，output 视图只在当前 step/output 周期有效。
class RemoteQueryPipeline {
public:
    // 为一条 SQL 同时创建指定布局的 RemoteSource 输入和输出校验管线。
    RemoteQueryPipeline(duckdb_connection connection, const std::string& sql,
                        const std::vector<protocol::BlockType>& input_layout,
                        const std::vector<protocol::BlockType>& output_layout, bool parallel = false);
    // 返回管线持有的唯一 RemoteSource 通道；引用在 RemoteQueryPipeline 析构前有效。
    RemotePageStream& input() { return input_; }
    // 推进内部 QueryPipeline；调用方必须串行使用，等待状态不代表输入已封口。
    QueryPipeline::Status step() { return pipeline_.step(); }
    // 读取当前 output chunk；字符串视图只在下次 step/output 或析构前有效。
    iceberg::ProjectedRows output() const { return pipeline_.output(output_layout_); }

private:
    const std::vector<protocol::BlockType> output_layout_;
    RemotePageStream input_;
    QueryPipeline pipeline_;
};

}
