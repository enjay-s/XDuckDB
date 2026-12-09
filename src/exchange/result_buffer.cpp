#include "exchange/result_buffer.hpp"

#include <stdexcept>
#include <utility>

namespace xduckdb::exchange {

ResultBuffer::ResultBuffer(std::size_t max_buffered_bytes) : limit_(max_buffered_bytes)
{
    if (limit_ == 0) {
        throw std::invalid_argument("A Trino result buffer needs a positive byte limit");
    }
}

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

void ResultBuffer::acknowledge(std::uint64_t token)
{
    const std::lock_guard<std::mutex> lock(mutex_);
    acknowledge_locked(token);
}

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

void ResultBuffer::finish()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    finished_ = true;
}

void ResultBuffer::destroy()
{
    const std::lock_guard<std::mutex> lock(mutex_);
    destroyed_ = true;
    pages_.clear();
    bytes_ = 0;
}

std::size_t ResultBuffer::buffered_bytes() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return bytes_;
}

std::uint64_t ResultBuffer::first_token() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return first_token_;
}

ResultAcknowledgements ResultBuffer::acknowledgements() const
{
    const std::lock_guard<std::mutex> lock(mutex_);
    return acknowledgements_;
}

}
