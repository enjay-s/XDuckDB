#pragma once

#include "protocol/task_update.hpp"

#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace xduckdb::task {

// 从队列取出的一个待执行 split；plan_node 指向 Fragment 中已绑定的来源节点。
struct WorkItem {
    // plan_node 标识 Trino PlanNode，split 是协议层已复制的 Iceberg 或 Remote 变体。
    std::string plan_node;
    protocol::Split split;
};

// SplitQueue 的可观测快照。queued 表示仍在 deque 中等待弹出；in_flight 由 ScanTask
// 另外统计已弹出但尚未完成的 split，避免把队列长度误当成全部调度中输入。
struct SplitQueueSnapshot {
    std::size_t queued = 0;
    std::int64_t queued_weight = 0;
};

// 保存一个 Task 内各 planNode 的 split 去重状态和待执行队列。
// 队列自身加锁；调用方仍需在 Task 状态锁内协调 update 与 step 的生命周期。
class SplitQueue {
public:
    // 由已验证的 Fragment 提供允许输入的节点集合。一个队列对应一个 Task 实例。
    explicit SplitQueue(std::unordered_set<std::string> sources);

    // 整批校验后原子应用：先验证来源、sequence、内容和封口状态，再提交 seen/work。
    // 跨更新重复提交相同 sequence 和内容只登记一次；函数不执行 split，也不处理已弹出工作。
    // 首包必须带 Fragment，已封口节点仍接受同一 split 的幂等重放。
    void apply(const protocol::TaskUpdate& update);
    // 取出一个待执行 split；队列空时返回 nullopt，不代表输入已经封口。
    std::optional<WorkItem> try_pop();
    // 复制当前待执行 split 数量；调用方持有 Task 状态锁即可得到一致快照。
    SplitQueueSnapshot snapshot() const;

    // 所有输入节点封口且待处理队列为空，或队列已被取消。
    // 该口径只表示 SplitQueue 的输入完成，不代表 ScanTask 完成；已取出 split 的
    // 执行进度和远端 EOS 由 Task 单独跟踪。
    bool input_complete() const;
    // 判断指定 planNode 是否已经收到 noMoreSplits。
    bool source_sealed(const std::string& node) const;
    // 取消队列，丢弃后续调度所需的待处理项；已取出的工作由 Task 负责收束。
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
