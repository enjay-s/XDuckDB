#pragma once

#include "protocol/task_update.hpp"

#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace xduckdb::task {

struct WorkItem {
    std::string plan_node;
    protocol::Split split;
};

class SplitQueue {
public:
    // 由已验证的 Fragment 提供允许输入的节点集合。一个队列对应一个 Task 实例。
    explicit SplitQueue(std::unordered_set<std::string> sources);
    void apply(const protocol::TaskUpdate& update);
    std::optional<WorkItem> try_pop();
    bool input_complete() const;
    bool source_sealed(const std::string& node) const;
    void cancel();

private:
    struct Source {
        std::unordered_map<std::uint64_t, protocol::Split> seen;
        bool no_more_splits = false;
    };

    mutable std::mutex mutex_;
    std::optional<std::string> fragment_;
    std::unordered_map<std::string, Source> sources_;
    std::deque<WorkItem> work_;
    bool canceled_ = false;
};

}
