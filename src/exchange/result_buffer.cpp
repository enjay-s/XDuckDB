#include "exchange/result_buffer.hpp"

#include <stdexcept>
#include <utility>

namespace xduckdb::exchange {

// 构造函数只固定不可变的字节预算；零预算无法合法承载任何非空 Trino Page。
ResultBuffer::ResultBuffer(std::size_t max_buffered_bytes) : limit_(max_buffered_bytes)
{
    if (limit_ == 0) {
        throw std::invalid_argument("A Trino result buffer needs a positive byte limit");
    }
}

// 尝试追加一页并保留页所有权。缓冲已满时返回 false 让生产者背压；关闭、销毁或非法页直接抛协议/生命周期异常。
bool ResultBuffer::try_push(std::string page)
{
    // 单页不得超过缓冲上限；总字节不足时返回 false 形成背压，而不是截断页面。
    const std::lock_guard<std::mutex> lock(mutex_);
    if (finished_ || destroyed_) {
        throw std::logic_error("Cannot write to a closed Trino result buffer");
    }
    if (page.empty() || page.size() > limit_) {
        throw std::invalid_argument("Page size cannot fit in the Trino result buffer");
    }
    if (page.size() > limit_ - bytes_) {
        return false;
    }
    pages_.push_back(std::move(page));
    bytes_ += pages_.back().size();
    return true;
}

// 读取从 token 开始的连续页。GET 隐式确认本次返回前缀，所以先推进水位再复制页，
// 使返回的 next_token、ACK 水位和已回收字节保持在同一个锁内快照。
ReadResult ResultBuffer::read(std::uint64_t token, std::size_t max_bytes)
{
    // GET 与 ACK 共用 token。先推进确认水位，再按 max_bytes 组装连续页，避免已确认页继续占用内存。
    const std::lock_guard<std::mutex> lock(mutex_);
    acknowledge_locked(token);
    if (token < first_token_) {
        return {token, token, false, {}};
    }
    if (pages_.empty()) {
        return {first_token_, first_token_, finished_ || destroyed_, {}};
    }
    ReadResult result{token, token, false, {}};
    auto remaining = max_bytes;
    for (const auto& page : pages_) {
        if (!result.pages.empty() && page.size() > remaining) {
            break;
        }
        result.pages.push_back(page);
        ++result.next_token;
        remaining = page.size() < remaining ? remaining - page.size() : 0;
    }
    return result;
}

// 显式 ACK 与 GET 的隐式 ACK 走同一水位逻辑；旧 token 幂等，越界 token 拒绝。
void ResultBuffer::acknowledge(std::uint64_t token)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    acknowledge_locked(token);
}

// 调用方必须持有 mutex_。token 可以等于当前末页的下一 token，但不能超过已发布范围。
void ResultBuffer::acknowledge_locked(std::uint64_t token)
{
    // token 必须落在已发布页范围内。丢弃已确认页并累计确认字节，供 Exchange 时序和资源回收使用。
    if (destroyed_ || token <= first_token_) {
        return;
    }
    if (token - first_token_ > pages_.size()) {
        throw std::invalid_argument("Trino result token is beyond the published pages");
    }
    const auto before = bytes_;
    while (first_token_ < token) {
        bytes_ -= pages_.front().size();
        pages_.pop_front();
        ++first_token_;
    }
    // 显式 ACK 与下一次 GET 共用 token。关闭缓冲时丢弃的页不计入确认。
    acknowledgements_.bytes += before - bytes_;
    acknowledgements_.last = std::chrono::steady_clock::now();
    if (!acknowledgements_.first) acknowledgements_.first = acknowledgements_.last;
}

// finish 只封闭后续生产，不删除已经发布的页；消费者仍可读取并等待完整 EOS。
void ResultBuffer::finish()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    finished_ = true;
}

// destroy 是 Task 终止路径的强制回收，不等消费者 ACK。调用方必须保证没有并发 GET/ACK
// 正在使用该缓冲；HTTP 层的 Task 锁和生命周期 owner 负责这个先后关系。
void ResultBuffer::destroy()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    destroyed_ = true;
    pages_.clear();
    bytes_ = 0;
}

// 返回锁内快照的未确认页字节数。该计数只覆盖 ResultBuffer 保留的序列化 Page，
// 不包含 HTTP 响应副本、DuckDB chunk、线程栈或进程 RSS。
std::size_t ResultBuffer::buffered_bytes() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return bytes_;
}

// 返回下一个尚未被连续确认前缀越过的 token。GET 隐式 ACK 后该值与 pages_ 队首同步推进。
std::uint64_t ResultBuffer::first_token() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return first_token_;
}

// 复制 ACK 统计快照。first/last 是 steady_clock 时间点，只用于 Exchange 时序诊断，
// 不代表消费者处理一页所需的完整端到端延迟。
ResultAcknowledgements ResultBuffer::acknowledgements() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return acknowledgements_;
}

}
