#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"

struct _duckdb_database;

namespace xduckdb::task {

class OrderedProjection {
public:
    explicit OrderedProjection(const plan::RemoteProjectionPlan& plan, _duckdb_database* database = nullptr);
    ~OrderedProjection();

    void add_source(const std::string& producer);
    void append(const std::string& producer, std::string_view page);
    void finish(const std::string& producer);
    bool needs_input(const std::string& producer) const;
    // 有序归并只在 Coordinator 已登记所有输入后拉取输出。
    std::optional<iceberg::EncodedProjection> next(std::size_t byte_limit);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
