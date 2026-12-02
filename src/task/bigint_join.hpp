#pragma once

#include "protocol/bigint_page.hpp"
#include "protocol/task_update.hpp"

#include <memory>

struct _duckdb_connection;

namespace xduckdb::task {

// 每个 Join Task 有独立 DuckDB 连接和两张临时输入表。
class BigintJoin {
public:
    BigintJoin(_duckdb_connection* connection, const protocol::BigintJoinPlan& plan);
    ~BigintJoin();
    void append(bool left, const protocol::BigintPage& page);
    std::optional<protocol::BigintPage> next();

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
