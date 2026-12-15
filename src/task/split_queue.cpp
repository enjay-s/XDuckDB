// SplitQueue 负责 TaskUpdate 中 split 的去重、顺序校验、封口和待执行队列。
// 所有状态由同一把 mutex 保护；本队列不跟踪已取出 split 的执行或远端 EOS。

#include "task/split_queue.hpp"

#include <stdexcept>
#include <utility>

namespace xduckdb::task {
namespace {

// 比较 Iceberg split 的全部执行相关字段，确保同一 sequence 不能复用为不同输入。
// sequence 只在单个 planNode 的更新流中标识一个 split；任何物理位置、删除文件或分区值变化
// 都意味着 Coordinator 不能把它当作同一 split 重放。
bool same_file(const iceberg::Split& a, const iceberg::Split& b)
{
    return a.path == b.path && a.start == b.start && a.length == b.length && a.file_size == b.file_size &&
           a.position_deletes == b.position_deletes && a.record_count == b.record_count && a.data_location == b.data_location &&
           a.spec_id == b.spec_id && a.partition_blocks == b.partition_blocks;
}

// 按 split 变体比较内容，Iceberg 与 Remote split 即使 sequence 相同也不能混用。
bool same_split(const protocol::Split& a, const protocol::Split& b)
{
    if (a.index() != b.index()) {
        return false;
    }
    if (protocol::split_weight(a) != protocol::split_weight(b)) {
        return false;
    }
    if (const auto file = std::get_if<protocol::IcebergSplit>(&a)) {
        return same_file(file->file, std::get<protocol::IcebergSplit>(b).file);
    }
    return std::get<protocol::RemoteSplit>(a) == std::get<protocol::RemoteSplit>(b);
}

// 读取不同 split 变体共有的 sequenceId。
std::uint64_t sequence(const protocol::Split& split)
{
    return std::visit([](const auto& value) { return value.sequence; }, split);
}

}

// 用 Fragment 中出现的 planNodeId 集合初始化来源状态。
SplitQueue::SplitQueue(std::unordered_set<std::string> sources)
{
    for (const auto& source : sources) {
        sources_.try_emplace(source);
    }
}

// 原子应用一整批 TaskUpdate；先完成全部校验和 pending 构造，再提交 seen、work 和封口状态。
// 该函数只修改队列元数据，不执行 split，也不处理已从 work_ 取出的工作项。
// 这样整批请求中的任一来源非法、sequence 冲突或封口后新增，都不会留下部分入队状态。
void SplitQueue::apply(const protocol::TaskUpdate& update)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (canceled_) {
        return;
    }
    if ((!fragment_ && !update.fragment) ||
        (fragment_ && update.fragment && *fragment_ != *update.fragment)) {
        throw std::invalid_argument("Missing or changed Trino Task Fragment");
    }

    // 先独立校验本批，防止一个无效来源把前面已经接受的来源留在半提交状态。
    // 同一 planNode 在一个请求中出现多次也按合同拒绝，避免“最后一个 assignment 覆盖”的歧义。
    std::unordered_set<std::string> updated_sources;
    std::deque<WorkItem> pending;
    for (const auto& assignment : update.assignments) {
        const auto it = sources_.find(assignment.plan_node);
        if (it == sources_.end() || !updated_sources.insert(assignment.plan_node).second) {
            throw std::invalid_argument("Invalid or duplicate Trino Task source");
        }
        const auto& source = it->second;
        std::unordered_set<std::uint64_t> batch_ids;
        for (const auto& split : assignment.splits) {
            const auto id = sequence(split);
            if (!batch_ids.insert(id).second) {
                throw std::invalid_argument("Duplicate Trino split sequence in one update");
            }
            const auto seen = source.seen.find(id);
            if (seen != source.seen.end()) {
                if (!same_split(seen->second, split)) {
                    throw std::invalid_argument("Trino split sequence was reused for different input");
                }
            } else {
                if (source.no_more_splits) {
                    throw std::invalid_argument("New Trino split after noMoreSplits");
                }
                pending.push_back({assignment.plan_node, split});
            }
        }
    }

    if (!fragment_) {
        fragment_ = update.fragment;
    }
    for (auto& item : pending) {
        sources_.at(item.plan_node).seen.emplace(sequence(item.split), item.split);
        work_.push_back(std::move(item));
    }
    for (const auto& assignment : update.assignments) {
        if (assignment.no_more_splits) {
            sources_.at(assignment.plan_node).no_more_splits = true;
        }
    }
}

// 取出队首待执行 split；调用方负责后续执行和失败重试，队列不再保留该工作项。
// 返回的 WorkItem 拥有 split 存储；调用方需自行把它接入 ScanTask 的执行/重试状态。
// 已弹出项不会再被 input_complete 的 work 队列口径计数，因此 Task 必须另外跟踪在途执行和 EOS。
std::optional<WorkItem> SplitQueue::try_pop()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (work_.empty()) {
        return std::nullopt;
    }
    auto item = std::move(work_.front());
    work_.pop_front();
    return item;
}

// 只返回队列自身持有的待执行数量；已弹出工作由 ScanTask 的 local_splits/scan/remotes 统计。
SplitQueueSnapshot SplitQueue::snapshot() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    std::int64_t queued_weight = 0;
    for (const auto& item : work_) {
        queued_weight = protocol::accumulate_split_weight(
            queued_weight, protocol::split_weight(item.split));
    }
    return {work_.size(), queued_weight};
}

// 判断所有来源均封口且队列为空；已取出但仍在执行的 split 不影响该队列口径。
bool SplitQueue::input_complete() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    if (canceled_) {
        return true;
    }
    if (!fragment_ || !work_.empty()) {
        return false;
    }
    for (const auto& entry : sources_) {
        if (!entry.second.no_more_splits) {
            return false;
        }
    }
    return true;
}

// 查询指定来源是否已收到 noMoreSplits，未知来源由上层保证不会查询。
bool SplitQueue::source_sealed(const std::string& node) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return sources_.at(node).no_more_splits;
}

// 取消后丢弃全部待执行和已记录 split；正在执行的工作由 ScanTask 单独取消。
void SplitQueue::cancel()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    canceled_ = true;
    sources_.clear();
    work_.clear();
    fragment_.reset();
}

}
