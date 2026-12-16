#pragma once

#include "protocol/task_update.hpp"

#include <cstdint>
#include <deque>
#include <stdexcept>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <array>
#include <string>

namespace xduckdb::task {

// Split 内容的 SHA-256 紧凑指纹。指纹只用于相同 sequence 的重放一致性判断，
// 不参与执行；完整 Split 仍只在 work_ 或 ScanTask 执行路径中短暂持有。
// 该机制按 SHA-256 实际碰撞概率处理冲突；若发生碰撞，不同内容可能被视为相同重放。
using SplitFingerprint = std::array<unsigned char, 32>;

// 容量拒绝的恢复语义。pending 拥塞会随 Worker 消费释放；批次超过空队列上限或
// tracked 累计额度时，同一 TaskUpdate 原样重试不会恢复。
enum class SplitQueueCapacityKind {
    pending_backpressure_retryable,
    batch_exceeds_pending_limit_permanent,
    tracked_limit_permanent,
};

// SplitQueue 的有界准入配置。零值表示不启用对应维度的限制，主要用于单元测试和
// 特殊本地回放；生产入口应同时设置数量和元数据字节上限，避免慢消费导致内存无界增长。
struct SplitQueueLimits {
    // 仍在 work_ 中等待弹出的 split 最大数量。该限制面向 Coordinator 的瞬时下发速度，
    // 弹出后会释放 pending 名额；已弹出但未完成的 split 由 ScanTask 另行统计。
    std::size_t max_pending_splits = 0;
    // Source.seen 为幂等重放保留的累计唯一 split 数量。即使 split 已弹出，重放合同仍
    // 需要内容指纹，因此该维度防止海量唯一 split 长期占用指纹表内存。
    std::size_t max_tracked_splits = 0;
    // work_ 中 split 元数据的估算字节上限。该值保护路径、删除文件和分区值等
    // 协议对象的堆内存，不等同于 Parquet 数据文件的逻辑字节或 DuckDB 扫描内存。
    std::uint64_t max_pending_metadata_bytes = 0;
    // Source.seen 中全部唯一 split 的保守指纹与表项估算字节上限。弹出只减少 pending
    // 字节，不减少 tracked 字节，因此重放能力和内存保留都在该限制内。
    std::uint64_t max_tracked_metadata_bytes = 0;
};

// 新批次会使待处理队列超过准入上限。HTTP 层将它映射为 503，Coordinator 可在
// Worker 消费后用同一 TaskUpdate 幂等重试；队列不会提交该批中的任何新 split。
// tracked 或单批永久超限由 kind 标明，HTTP 层不能继续附加可重试语义。
class SplitQueueCapacityExceeded : public std::runtime_error {
public:
    SplitQueueCapacityExceeded(SplitQueueCapacityKind kind, std::string message,
                               std::size_t pending_splits, std::size_t tracked_splits,
                               std::size_t incoming_splits, std::size_t pending_split_limit,
                               std::size_t tracked_split_limit, std::uint64_t pending_metadata_bytes,
                               std::uint64_t tracked_metadata_bytes, std::uint64_t incoming_metadata_bytes,
                               std::uint64_t pending_metadata_limit, std::uint64_t tracked_metadata_limit)
        : std::runtime_error(std::move(message)), kind_(kind), queued_splits_(pending_splits),
          tracked_splits_(tracked_splits),
          incoming_splits_(incoming_splits), split_limit_(pending_split_limit),
          tracked_split_limit_(tracked_split_limit), queued_metadata_bytes_(pending_metadata_bytes),
          tracked_metadata_bytes_(tracked_metadata_bytes), incoming_metadata_bytes_(incoming_metadata_bytes),
          metadata_limit_(pending_metadata_limit), tracked_metadata_limit_(tracked_metadata_limit) {}

    SplitQueueCapacityKind kind() const { return kind_; }
    bool retryable() const
    {
        return kind_ == SplitQueueCapacityKind::pending_backpressure_retryable;
    }
    std::size_t queued_splits() const { return queued_splits_; }
    std::size_t tracked_splits() const { return tracked_splits_; }
    std::size_t incoming_splits() const { return incoming_splits_; }
    std::size_t split_limit() const { return split_limit_; }
    std::size_t tracked_split_limit() const { return tracked_split_limit_; }
    std::uint64_t queued_metadata_bytes() const { return queued_metadata_bytes_; }
    std::uint64_t tracked_metadata_bytes() const { return tracked_metadata_bytes_; }
    std::uint64_t incoming_metadata_bytes() const { return incoming_metadata_bytes_; }
    std::uint64_t metadata_limit() const { return metadata_limit_; }
    std::uint64_t tracked_metadata_limit() const { return tracked_metadata_limit_; }

private:
    SplitQueueCapacityKind kind_;
    std::size_t queued_splits_;
    std::size_t tracked_splits_;
    std::size_t incoming_splits_;
    std::size_t split_limit_;
    std::size_t tracked_split_limit_;
    std::uint64_t queued_metadata_bytes_;
    std::uint64_t tracked_metadata_bytes_;
    std::uint64_t incoming_metadata_bytes_;
    std::uint64_t metadata_limit_;
    std::uint64_t tracked_metadata_limit_;
};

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
    // 当前 work_ 中 split 元数据的估算字节数，便于诊断容量配置和慢消费积压。
    std::uint64_t queued_metadata_bytes = 0;
    // Source.seen 中仍用于幂等重放的全部唯一 split 指纹表项估算字节数。
    std::uint64_t tracked_metadata_bytes = 0;
};

// 保存一个 Task 内各 planNode 的 split 去重状态和待执行队列。
// 队列自身加锁；调用方仍需在 Task 状态锁内协调 update 与 step 的生命周期。
class SplitQueue {
public:
    // 由已验证的 Fragment 提供允许输入的节点集合。一个队列对应一个 Task 实例。
    // limits 控制待处理队列的数量和元数据容量；默认不限制以保持既有单元语义。
    explicit SplitQueue(std::unordered_set<std::string> sources, SplitQueueLimits limits = {});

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
    // 返回当前准入配置；HTTP 和诊断层可据此生成有界错误信息。
    const SplitQueueLimits& limits() const { return limits_; }

private:
    struct Source {
        std::unordered_map<std::uint64_t, SplitFingerprint> seen;
        bool no_more_splits = false;
    };

    mutable std::mutex mutex_;
    std::optional<std::string> fragment_;
    std::unordered_map<std::string, Source> sources_;
    std::deque<WorkItem> work_;
    SplitQueueLimits limits_;
    std::uint64_t pending_metadata_bytes_ = 0;
    std::uint64_t tracked_metadata_bytes_ = 0;
    std::size_t tracked_splits_ = 0;
    bool canceled_ = false;
};

}
