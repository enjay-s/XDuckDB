#include "task/split_queue.hpp"

#include <stdexcept>
#include <utility>

namespace xduckdb::task {
namespace {

bool same_file(const iceberg::Split& a, const iceberg::Split& b)
{
    return a.path == b.path && a.start == b.start && a.length == b.length && a.file_size == b.file_size &&
           a.position_deletes == b.position_deletes && a.record_count == b.record_count && a.data_location == b.data_location &&
           a.spec_id == b.spec_id && a.partition_blocks == b.partition_blocks;
}

bool same_split(const protocol::Split& a, const protocol::Split& b)
{
    if (a.index() != b.index()) {
        return false;
    }
    if (const auto file = std::get_if<protocol::IcebergSplit>(&a)) {
        return same_file(file->file, std::get<protocol::IcebergSplit>(b).file);
    }
    return std::get<protocol::RemoteSplit>(a) == std::get<protocol::RemoteSplit>(b);
}

std::uint64_t sequence(const protocol::Split& split)
{
    return std::visit([](const auto& value) { return value.sequence; }, split);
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

bool SplitQueue::source_sealed(const std::string& node) const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return sources_.at(node).no_more_splits;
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
