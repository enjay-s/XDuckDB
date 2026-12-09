#include "exchange/broadcast_buffer.hpp"

#include <algorithm>
#include <stdexcept>

namespace xduckdb::exchange {

BroadcastBuffer::BroadcastBuffer(std::size_t limit) : limit_(limit)
{
    if (limit == 0) {
        throw std::invalid_argument("A broadcast buffer needs a positive byte limit");
    }
}

void BroadcastBuffer::validate_update(const protocol::OutputBuffers& buffers) const
{
    // 版本只能前进或重放旧版本；最终配置不得删除已存在消费者，防止正在读取的下游被静默摘除。
    if (buffers.type != protocol::OutputBuffers::Type::broadcast) {
        throw std::invalid_argument("Expected Trino BROADCAST output buffers");
    }
    if (config_ && buffers.version < config_->version) {
        return;
    }
    if (config_ && ((config_->consumers & buffers.consumers) != config_->consumers ||
        ((buffers.version == config_->version || config_->finalized) &&
         (buffers.consumers != config_->consumers || buffers.finalized != config_->finalized)))) {
        throw std::invalid_argument("Invalid Trino broadcast buffer transition");
    }
    if (buffers.finalized) {
        for (std::size_t id = 0; id < consumers_.size(); ++id) {
            if (consumers_[id] && !buffers.consumers.test(id)) {
                throw std::invalid_argument("Final Trino broadcast buffers omit an existing consumer");
            }
        }
    }
}

void BroadcastBuffer::configure(const protocol::OutputBuffers& buffers)
{
    // 首次配置或更高版本才创建消费者。未封口阶段允许后加入消费者，封口后必须执行严格一致性校验。
    if (config_ && buffers.version <= config_->version) {
        return;
    }
    config_ = buffers;
    for (std::size_t id = 0; id < consumers_.size(); ++id) {
        if (buffers.consumers.test(id) && !consumers_[id]) {
            consumers_[id].emplace();
        }
    }
    reclaim();
}

bool BroadcastBuffer::can_add_buffers() const
{
    return !aborted_ && (!config_ || !config_->finalized);
}

bool BroadcastBuffer::has_consumer(std::uint32_t id) const
{
    return id < consumers_.size() && (consumers_[id].has_value() || can_add_buffers());
}

BroadcastBuffer::Consumer& BroadcastBuffer::consumer(std::uint32_t id)
{
    if (!has_consumer(id)) {
        throw std::out_of_range("Unknown Trino broadcast consumer");
    }
    if (!consumers_[id]) {
        consumers_[id].emplace();
    }
    return *consumers_[id];
}

bool BroadcastBuffer::push(std::string& page)
{
    // 所有消费者都已关闭时直接吸收页面；否则按最慢消费者的共享队列容量做背压。
    if (finished_ || aborted_ || page.empty() || page.size() > limit_) {
        throw std::invalid_argument("Invalid Trino broadcast page");
    }
    if (drained()) {
        return true;
    }
    if (page.size() > limit_ - bytes_) {
        return false;
    }
    pages_.push_back(std::move(page));
    bytes_ += pages_.back().size();
    ++end_;
    return true;
}

ReadResult BroadcastBuffer::read(std::uint32_t id, std::uint64_t token, std::size_t max_bytes)
{
    // 每个消费者维护独立 token，但页面存储共享。封口且所有消费者追平后才返回 EOS。
    acknowledge(id, token);
    const auto& reader = *consumers_[id];
    if (token < reader.token) {
        return {token, token, false, {}};
    }
    if (reader.closed || aborted_) {
        return {reader.token, reader.token, true, {}};
    }
    // 封口前继续发页，但延后 EOS，避免下游结束后取消仍在等待最终配置的生产者。
    ReadResult result{token, token, finished_ && !can_add_buffers() && token == end_, {}};
    auto remaining = max_bytes;
    for (auto next = token; next < end_; ++next) {
        const auto& page = pages_.at(next - base_);
        if (!result.pages.empty() && page.size() > remaining) {
            break;
        }
        result.pages.push_back(page);
        ++result.next_token;
        remaining = page.size() < remaining ? remaining - page.size() : 0;
    }
    return result;
}

void BroadcastBuffer::acknowledge(std::uint32_t id, std::uint64_t token)
{
    // 更新该消费者的读水位并尝试回收所有消费者都已越过的共享页。
    // 校验 token 后才允许结果请求登记一个新消费者。
    if (!aborted_ && token > end_) {
        throw std::invalid_argument("Trino broadcast token exceeds the published range");
    }
    auto& reader = consumer(id);
    if (!reader.closed && token > reader.token) {
        reader.token = token;
        reclaim();
    }
}

void BroadcastBuffer::close(std::uint32_t id)
{
    consumer(id).closed = true;
    reclaim();
}

void BroadcastBuffer::finish()
{
    finished_ = true;
}

void BroadcastBuffer::abort()
{
    // Task 失败或取消时丢弃共享页并关闭所有消费者；后续读取立即得到终止状态。
    aborted_ = true;
    pages_.clear();
    bytes_ = 0;
    base_ = end_;
    for (auto& reader : consumers_) {
        if (reader) {
            reader->closed = true;
        }
    }
}

bool BroadcastBuffer::drained() const
{
    return config_ && config_->finalized && std::none_of(consumers_.begin(), consumers_.end(), [](const auto& reader) {
        return reader && !reader->closed;
    });
}

void BroadcastBuffer::reclaim()
{
    // 回收水位取所有未关闭消费者的最小 token；已关闭消费者不再阻挡共享页释放。
    if (!config_ || !config_->finalized) {
        return;
    }
    auto head = end_;
    for (const auto& reader : consumers_) {
        if (reader && !reader->closed) {
            head = std::min(head, reader->token);
        }
    }
    while (base_ < head) {
        bytes_ -= pages_.front().size();
        pages_.pop_front();
        ++base_;
    }
}

}
