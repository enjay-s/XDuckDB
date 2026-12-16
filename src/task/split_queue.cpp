// SplitQueue 负责 TaskUpdate 中 split 的去重、顺序校验、封口和待执行队列。
// 所有状态由同一把 mutex 保护；本队列不跟踪已取出 split 的执行或远端 EOS。

#include "task/split_queue.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace xduckdb::task {
namespace {

// 长度前缀写入避免相邻字符串或数组字段在哈希输入中产生歧义。
void write_digest_bytes(EVP_MD_CTX* context, const void* data, std::size_t size)
{
    if (size != 0) {
        EVP_DigestUpdate(context, data, size);
    }
}

void write_digest_size(EVP_MD_CTX* context, std::uint64_t value)
{
    write_digest_bytes(context, &value, sizeof(value));
}

void write_digest_string(EVP_MD_CTX* context, const std::string& value)
{
    write_digest_size(context, value.size());
    write_digest_bytes(context, value.data(), value.size());
}

void write_digest_optional_spec(EVP_MD_CTX* context, const std::optional<std::uint32_t>& value)
{
    write_digest_size(context, value.has_value() ? 1 : 0);
    if (value) {
        write_digest_size(context, *value);
    }
}

void write_digest_position_deletes(EVP_MD_CTX* context,
                                  const std::vector<iceberg::PositionDelete>& deletes)
{
    write_digest_size(context, deletes.size());
    for (const auto& delete_file : deletes) {
        write_digest_string(context, delete_file.path);
        write_digest_size(context, delete_file.file_size);
        write_digest_size(context, delete_file.record_count);
    }
}

void write_digest_partition_blocks(EVP_MD_CTX* context, const std::vector<std::string>& blocks)
{
    write_digest_size(context, blocks.size());
    for (const auto& block : blocks) {
        write_digest_string(context, block);
    }
}

// 计算全部执行相关字段的 SHA-256。sequence 本身由 Source 的键保存，不进入内容指纹；
// 任何物理位置、删除文件、分区值、远端 producer 或权重变化都会改变指纹。
// 长度前缀防止相邻字段拼接歧义；SHA-256 碰撞仍按其概率作为已知残余风险。
SplitFingerprint split_fingerprint(const protocol::Split& split)
{
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!context || EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Could not initialize Split content fingerprint");
    }

    write_digest_size(context.get(), split.index());
    write_digest_size(context.get(), static_cast<std::uint64_t>(protocol::split_weight(split)));
    std::visit([&](const auto& value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, protocol::IcebergSplit>) {
            const auto& file = value.file;
            write_digest_string(context.get(), file.path);
            write_digest_size(context.get(), file.start);
            write_digest_size(context.get(), file.length);
            write_digest_size(context.get(), file.file_size);
            write_digest_position_deletes(context.get(), file.position_deletes);
            write_digest_size(context.get(), file.record_count);
            write_digest_string(context.get(), file.data_location);
            write_digest_optional_spec(context.get(), file.spec_id);
            write_digest_partition_blocks(context.get(), file.partition_blocks);
        } else {
            write_digest_string(context.get(), value.producer);
            write_digest_size(context.get(), value.port);
            write_digest_size(context.get(), value.buffer);
            write_digest_string(context.get(), value.host);
            write_digest_size(context.get(), value.tls ? 1 : 0);
        }
    }, split);

    SplitFingerprint digest{};
    unsigned int digest_length = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &digest_length) != 1 ||
        digest_length != digest.size()) {
        throw std::runtime_error("Could not finalize Split content fingerprint");
    }
    return digest;
}

// 读取不同 split 变体共有的 sequenceId。
std::uint64_t sequence(const protocol::Split& split)
{
    return std::visit([](const auto& value) { return value.sequence; }, split);
}

// 保守估算一个已解码 Split 占有的协议元数据字节，包含字符串容量和动态数组元素。
// 该估算用于准入保护，不声称等于 malloc 实际分配、DuckDB 扫描内存或 Parquet 数据大小。
std::uint64_t add_metadata_bytes(std::uint64_t total, std::uint64_t additional)
{
    if (additional > std::numeric_limits<std::uint64_t>::max() - total) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return total + additional;
}

std::uint64_t string_metadata_bytes(const std::string& value)
{
    // capacity 覆盖 libstdc++ 的堆缓冲和少量分配器余量；SSO 容量也计入有界估算。
    return static_cast<std::uint64_t>(value.size() + value.capacity() + sizeof(std::string));
}

std::uint64_t add_iceberg_metadata_bytes(std::uint64_t total, const iceberg::Split& file)
{
    total = add_metadata_bytes(total, string_metadata_bytes(file.path));
    total = add_metadata_bytes(total, string_metadata_bytes(file.data_location));
    total = add_metadata_bytes(total, file.partition_blocks.size() * sizeof(std::string));
    for (const auto& block : file.partition_blocks) {
        total = add_metadata_bytes(total, string_metadata_bytes(block));
    }
    total = add_metadata_bytes(total, file.position_deletes.size() * sizeof(iceberg::PositionDelete));
    for (const auto& delete_file : file.position_deletes) {
        total = add_metadata_bytes(total, string_metadata_bytes(delete_file.path));
    }
    return total;
}

std::uint64_t metadata_bytes(const protocol::Split& split)
{
    std::uint64_t total = sizeof(protocol::Split);
    return std::visit([&](const auto& value) {
        total = add_metadata_bytes(total, sizeof(value));
        using Value = typename std::remove_cv<typename std::remove_reference<decltype(value)>::type>::type;
        if constexpr (std::is_same<Value, protocol::IcebergSplit>::value) {
            return add_iceberg_metadata_bytes(total, value.file);
        } else {
            total = add_metadata_bytes(total, string_metadata_bytes(value.producer));
            total = add_metadata_bytes(total, string_metadata_bytes(value.host));
            return total;
        }
    }, split);
}

// 指纹表项按保守的节点、键和 32 字节摘要估算，避免把哈希表实现细节当成精确 malloc 数。
constexpr std::uint64_t fingerprint_entry_bytes = 128;

void throw_capacity_exceeded(const SplitQueueLimits& limits, std::size_t pending_splits,
                             std::size_t tracked_splits, std::size_t incoming_splits,
                             std::uint64_t pending_bytes, std::uint64_t tracked_bytes,
                             std::uint64_t incoming_bytes, SplitQueueCapacityKind kind)
{
    throw SplitQueueCapacityExceeded(
        kind, "Split queue capacity exceeded", pending_splits, tracked_splits, incoming_splits,
        limits.max_pending_splits, limits.max_tracked_splits, pending_bytes, tracked_bytes, incoming_bytes,
        limits.max_pending_metadata_bytes, limits.max_tracked_metadata_bytes);
}

}

// 用 Fragment 中出现的 planNodeId 集合初始化来源状态。
SplitQueue::SplitQueue(std::unordered_set<std::string> sources, SplitQueueLimits limits)
    : limits_(limits)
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
    std::uint64_t incoming_metadata = 0;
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
                if (seen->second != split_fingerprint(split)) {
                    throw std::invalid_argument("Trino split sequence was reused for different input");
                }
            } else {
                if (source.no_more_splits) {
                    throw std::invalid_argument("New Trino split after noMoreSplits");
                }
                incoming_metadata = add_metadata_bytes(incoming_metadata, metadata_bytes(split));
                pending.push_back({assignment.plan_node, split});
            }
        }
    }

    // 所有来源、sequence 和内容都已校验后再检查容量，保证超限错误不会产生部分提交。
    const auto tracked_incoming_bytes = static_cast<std::uint64_t>(pending.size()) * fingerprint_entry_bytes;
    if (limits_.max_pending_splits != 0 && work_.size() + pending.size() > limits_.max_pending_splits) {
        const auto kind = pending.size() > limits_.max_pending_splits
                              ? SplitQueueCapacityKind::batch_exceeds_pending_limit_permanent
                              : SplitQueueCapacityKind::pending_backpressure_retryable;
        throw_capacity_exceeded(limits_, work_.size(), tracked_splits_, pending.size(), pending_metadata_bytes_,
                               tracked_metadata_bytes_, incoming_metadata, kind);
    }
    if (limits_.max_tracked_splits != 0 && tracked_splits_ + pending.size() > limits_.max_tracked_splits) {
        throw_capacity_exceeded(limits_, work_.size(), tracked_splits_, pending.size(), pending_metadata_bytes_,
                               tracked_metadata_bytes_, incoming_metadata,
                               SplitQueueCapacityKind::tracked_limit_permanent);
    }
    if (limits_.max_pending_metadata_bytes != 0 &&
        add_metadata_bytes(pending_metadata_bytes_, incoming_metadata) > limits_.max_pending_metadata_bytes) {
        const auto kind = incoming_metadata > limits_.max_pending_metadata_bytes
                              ? SplitQueueCapacityKind::batch_exceeds_pending_limit_permanent
                              : SplitQueueCapacityKind::pending_backpressure_retryable;
        throw_capacity_exceeded(limits_, work_.size(), tracked_splits_, pending.size(), pending_metadata_bytes_,
                               tracked_metadata_bytes_, incoming_metadata, kind);
    }
    if (limits_.max_tracked_metadata_bytes != 0 &&
        add_metadata_bytes(tracked_metadata_bytes_, tracked_incoming_bytes) >
            limits_.max_tracked_metadata_bytes) {
        throw_capacity_exceeded(limits_, work_.size(), tracked_splits_, pending.size(), pending_metadata_bytes_,
                               tracked_metadata_bytes_, incoming_metadata,
                               SplitQueueCapacityKind::tracked_limit_permanent);
    }

    if (!fragment_) {
        fragment_ = update.fragment;
    }
    for (auto& item : pending) {
        sources_.at(item.plan_node).seen.emplace(sequence(item.split), split_fingerprint(item.split));
        work_.push_back(std::move(item));
    }
    tracked_splits_ += pending.size();
    pending_metadata_bytes_ = add_metadata_bytes(pending_metadata_bytes_, incoming_metadata);
    tracked_metadata_bytes_ = add_metadata_bytes(tracked_metadata_bytes_, tracked_incoming_bytes);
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
    const auto released_metadata = metadata_bytes(work_.front().split);
    auto item = std::move(work_.front());
    work_.pop_front();
    pending_metadata_bytes_ -= std::min(pending_metadata_bytes_, released_metadata);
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
    return {work_.size(), queued_weight, pending_metadata_bytes_, tracked_metadata_bytes_};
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
    pending_metadata_bytes_ = 0;
    tracked_metadata_bytes_ = 0;
    tracked_splits_ = 0;
}

}
