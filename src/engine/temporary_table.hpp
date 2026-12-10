#pragma once

#include "engine/bigint_chunk.hpp"
#include "iceberg/parquet_scan.hpp"

namespace xduckdb::engine {

// 表名和查询由执行器生成，列名固定为 c0、c1 等。
std::string column_name(std::size_t channel);
// 读取一个 DuckDB chunk 并按输出布局复制为投影行；返回值拥有独立内存，可在 chunk 销毁后使用。
iceberg::ProjectedRows read_projection_chunk(duckdb_data_chunk chunk, const std::vector<protocol::BlockType>& layout);
// 把一批投影页按 layout 写入调用方提供的 DuckDB chunk；字符串载荷在调用期间读取，函数不保存视图。
void write_projection_chunk(duckdb_data_chunk chunk, const protocol::ProjectionPage& columns,
                            std::size_t start, std::size_t count);

// 将投影批次写入 DuckDB 临时表并维护 Appender 和待刷新字节。
class TemporaryTable {
public:
    // 在调用方连接上创建临时表和 Appender。layout 决定 DuckDB 存储类型和列顺序。
    TemporaryTable(duckdb_connection connection, const std::string& name,
                   const std::vector<protocol::BlockType>& layout);
    // 关闭 Appender 并释放临时表相关 DuckDB 句柄；连接由调用方继续拥有。
    ~TemporaryTable();
    // 把输入复制到内部批次，调用方可在返回后立即释放本批的列数据。
    void append(const protocol::ProjectionPage& rows);

    // 提交最后一批并关闭 Appender。调用方在成功返回后读取临时表。
    void finish();

private:
    // 把当前输入 chunk 提交给 Appender，并把待记账字节清零；失败时通过 fail 转换为异常。
    void flush();
    // 读取并销毁 Appender 错误数据，转换为资源错误或运行时异常后必定抛出，不返回调用方。
    [[noreturn]] void fail(const char* operation);

    std::vector<protocol::BlockType> layout_;
    DataChunk chunk_;
    duckdb_appender appender_ = nullptr;
    std::size_t pending_bytes_ = 0;
};

// 从临时表流式读取固定布局的投影行；当前批次中的变长视图须及时消费。
class ProjectionStream {
public:
    // 准备并启动流式查询；输出布局用于把 DuckDB chunk 转成 Trino ProjectionPage。
    ProjectionStream(duckdb_connection connection, const std::string& sql,
                     std::vector<protocol::BlockType> layout);
    // 释放流式查询结果句柄；仍被外部引用的变长 chunk 必须先完成消费。
    ~ProjectionStream();
    ProjectionStream(const ProjectionStream&) = delete;
    ProjectionStream& operator=(const ProjectionStream&) = delete;

    // 变长列引用当前 chunk，调用方须在下次读取前消费。
    std::optional<iceberg::ProjectedRows> next();

private:
    std::vector<protocol::BlockType> layout_;
    duckdb_result result_{};
    DataChunk chunk_;
};

}
