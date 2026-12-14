#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"
#include "task/resource_limit.hpp"

struct _duckdb_database;

namespace xduckdb::task {

// 多生产者有序归并、排序或 TopN 执行器。输出视图归内部 DuckDB chunk 或有界归并状态所有。
class OrderedProjection {
public:
    // database 用于需要 DuckDB 临时排序能力的路径；为空时使用进程内有界归并。
    // plan 决定输出通道、排序键、NULL 顺序和 TopN 上限，构造后不再修改。
    explicit OrderedProjection(const plan::RemoteProjectionPlan& plan, _duckdb_database* database = nullptr,
                              QueryMemoryLimit memory_limit = {});
    // 释放有界归并状态和 DuckDB 排序资源；调用方必须保证没有 next() 批次仍在使用。
    ~OrderedProjection();

    // 登记一个远端生产者。重复登记同一 producer 必须幂等；有序归并必须等待所有登记输入封口。
    void add_source(const std::string& producer);
    // 加入某生产者的一个 Trino Page；page 字符串在调用返回后可释放。
    void append(const std::string& producer, std::string_view page);
    // 标记某生产者的输入已经到达 EOS。
    void finish(const std::string& producer);
    // 判断该生产者是否还有未处理页或尚未封口。
    bool needs_input(const std::string& producer) const;
    // 有序归并只在 Coordinator 已登记所有输入后拉取输出。
    std::optional<iceberg::EncodedProjection> next(std::size_t byte_limit);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
