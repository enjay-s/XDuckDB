#pragma once

#include "engine/query_pipeline.hpp"

#include <chrono>

namespace xduckdb::engine {

struct RemotePageWork {
    std::chrono::nanoseconds framing{0};
    std::chrono::nanoseconds decode{0};
    std::chrono::nanoseconds chunk{0};
    std::uint64_t pages = 0;
    std::uint64_t rows = 0;

    RemotePageWork& operator+=(const RemotePageWork& other)
    {
        framing += other.framing;
        decode += other.decode;
        chunk += other.chunk;
        pages += other.pages;
        rows += other.rows;
        return *this;
    }
};

// 每个计划输入独立等待。ScanTask 持有 split、取页与重试状态。
class RemotePageStream {
public:
    struct State;
    static constexpr auto function_name = "xduckdb_remote_pages";

    static void register_function(duckdb_connection connection);

    RemotePageStream(duckdb_connection connection, std::vector<protocol::BlockType> layout, std::size_t channel = 0);
    ~RemotePageStream();
    RemotePageStream(const RemotePageStream&) = delete;
    RemotePageStream& operator=(const RemotePageStream&) = delete;

    // DuckDB 输入暂空并已登记唤醒回调时返回 true。
    bool waiting() const;
    std::size_t retained_page_bytes() const;
    RemotePageWork work() const;
    // 接管 Trino 响应体，校验页数并唤醒 DuckDB。分路投影由 Task 计划持有。
    void push(std::string body, std::uint64_t page_count, const protocol::PageProjection* projection = nullptr);
    // 调用方保留字符串存储，直到输入再次进入 waiting 或销毁。
    void push(iceberg::ProjectedRows rows);
    // 所有上游结束后封闭输入，并唤醒仍在等待的 DuckDB 算子。
    void finish();

private:
    duckdb_connection connection_;
    std::string key_;
    std::shared_ptr<State> state_;
};

class RemoteQueryPipeline {
public:
    RemoteQueryPipeline(duckdb_connection connection, const std::string& sql,
                        const std::vector<protocol::BlockType>& input_layout,
                        const std::vector<protocol::BlockType>& output_layout);
    RemotePageStream& input() { return input_; }
    QueryPipeline::Status step() { return pipeline_.step(); }
    iceberg::ProjectedRows output() const { return pipeline_.output(output_layout_); }

private:
    const std::vector<protocol::BlockType>& output_layout_;
    RemotePageStream input_;
    QueryPipeline pipeline_;
};

}
