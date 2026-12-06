#pragma once

#include "engine/temporary_table.hpp"

namespace xduckdb::engine {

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

    bool waiting() const;
    void push(std::string body, std::uint64_t page_count);
    // 调用方保留字符串存储，直到输入再次进入 waiting 或销毁。
    void push(iceberg::ProjectedRows rows);
    void finish();

private:
    duckdb_connection connection_;
    std::string key_;
    std::shared_ptr<State> state_;
};

}
