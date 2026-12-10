#include "exchange/broadcast_buffer.hpp"

#include <algorithm>
#include <stdexcept>

namespace xduckdb::exchange {

// 广播缓冲同样使用未确认共享页字节预算；0 或空 Page 都不能形成合法广播数据。
BroadcastBuffer::BroadcastBuffer(std::size_t limit) : limit_(limit)
{
    if (limit == 0) {
        throw std::invalid_argument("A broadcast buffer needs a positive byte limit");
    }
}

// 校验版本化消费者集合。旧版本重放必须兼容；同版本或已封口后的配置不得缩减、
// 替换或新增消费者，避免正在读取的下游被协议更新静默摘除。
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

// 应用一个可接受的输出缓冲版本并懒创建消费者。未封口时允许新消费者加入，
// 封口后严格以已校验配置为准；随后尝试按最小消费水位回收共享页。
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

// 是否仍可登记迟到消费者。已 abort 或最终配置已经封口后，输出拓扑不再开放。
bool BroadcastBuffer::can_add_buffers() const
{
    return !aborted_ && (!config_ || !config_->finalized);
}

// 只读判断消费者编号是否在固定数组范围内。未封口时即使尚未懒创建，也允许结果请求
// 先登记该消费者；这里不修改状态，调用方随后通过 consumer() 完成创建。
bool BroadcastBuffer::has_consumer(std::uint32_t id) const
{
    return id < consumers_.size() && (consumers_[id].has_value() || can_add_buffers());
}

// 取得消费者状态并在允许加入时懒创建。该函数只在 Task 状态锁内调用，不自行加锁；
// 越界或已 abort 的编号抛出 out_of_range，HTTP 层据此返回 404 而不是创建游离消费者。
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

// 接收一页共享数据。page 以左值引用传入并在成功入队时移动，失败或背压时仍归调用方；
// 所有消费者已关闭时页面被逻辑吸收且不占预算，容量不足返回 false 让生产侧保留原页重试。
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

// 读取指定消费者的独立 token。读取会推进该消费者的确认位置；共享页仍保留到所有
// 未关闭消费者越过对应前缀，不能按单个最快消费者的 token 直接删除。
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

// 推进单个消费者的读水位。token 超过已发布末位置属于协议错误；回收只在完整消费者
// 配置存在且最终封口后执行，防止迟到配置需要的页被提前释放。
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

// 关闭消费者后，它不再阻挡共享页回收；其余消费者仍可继续读取同一页集合。
void BroadcastBuffer::close(std::uint32_t id)
{
    consumer(id).closed = true;
    reclaim();
}

// finish 标记生产者不会再追加页，但在最终消费者配置到达并全部关闭前，不把缓冲声明为 drained。
void BroadcastBuffer::finish()
{
    finished_ = true;
}

// abort 用于 Task 失败或取消。它立即清空共享页并把所有已知消费者置为关闭，
// 后续读取返回 complete=true，使 HTTP/Exchange 层进入终态错误收敛而不是继续等待。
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

// drained 同时要求最终配置已封口且每个已知消费者都已关闭。仅有 finished 或全部读取
// 到 token 末位并不足够，因为消费者可能仍需显式关闭来解除广播拓扑的生命周期。
bool BroadcastBuffer::drained() const
{
    return config_ && config_->finalized && std::none_of(consumers_.begin(), consumers_.end(), [](const auto& reader) {
        return reader && !reader->closed;
    });
}

// 按所有未关闭消费者的最小 token 回收连续前缀。已关闭消费者不参与水位，
// 因此一个慢消费者不会阻塞其他消费者读取，也不会让其未确认页被误删。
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
