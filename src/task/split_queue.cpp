#include "task/split_queue.hpp"

#include <stdexcept>
#include <utility>

namespace xduckdb::task {
namespace {

bool same_file(const iceberg::Split& a, const iceberg::Split& b)
{
    return a.path == b.path && a.start == b.start && a.length == b.length && a.file_size == b.file_size;
}

}

SplitQueue::SplitQueue(std::unordered_set<std::string> sources)
{
    for (const auto& source : sources) {
        sources_.try_emplace(source);
    }
}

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
            if (!batch_ids.insert(split.sequence).second) {
                throw std::invalid_argument("Duplicate Trino split sequence in one update");
            }
            const auto seen = source.seen.find(split.sequence);
            if (seen != source.seen.end()) {
                if (!same_file(seen->second, split.file)) {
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
        sources_.at(item.plan_node).seen.emplace(item.split.sequence, item.split.file);
        work_.push_back(std::move(item));
    }
    for (const auto& assignment : update.assignments) {
        if (assignment.no_more_splits) {
            sources_.at(assignment.plan_node).no_more_splits = true;
        }
    }
}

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

void SplitQueue::cancel()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    canceled_ = true;
    sources_.clear();
    work_.clear();
    fragment_.reset();
}

}
