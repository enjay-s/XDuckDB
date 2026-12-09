#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace xduckdb::exchange {

// token 是本次读取起点，next_token 是消费本次返回的所有页后可确认的位置。
// 空结果可表示尚未产出数据，complete 为 true 才表示该缓冲已结束。
struct ReadResult {
    std::uint64_t token;
    std::uint64_t next_token;
    bool complete;
    std::vector<std::string> pages;
};

struct ResultAcknowledgements {
    std::uint64_t bytes = 0;
    std::optional<std::chrono::steady_clock::time_point> first;
    std::optional<std::chrono::steady_clock::time_point> last;
};

class ResultBuffer {
public:
    explicit ResultBuffer(std::size_t max_buffered_bytes);

    // false 表示已发布的未确认页占满额度。调用方保留自己的原页并在确认后重试。
    bool try_push(std::string page);

    // 读取也会确认 token 之前的页。返回值拥有页副本，第一张完整页允许超过 max_bytes。
    // 读到已回收的位置返回未完成空页，超过已发布范围则拒绝。
    ReadResult read(std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint64_t token);

    // 停止生产，已发布的页继续可读。destroy 会立即释放缓冲中的页。
    void finish();
    void destroy();
    std::size_t buffered_bytes() const;
    std::uint64_t first_token() const;
    ResultAcknowledgements acknowledgements() const;

private:
    void acknowledge_locked(std::uint64_t token);

    mutable std::mutex mutex_;
    const std::size_t limit_;
    std::deque<std::string> pages_;
    std::uint64_t first_token_ = 0;
    std::size_t bytes_ = 0;
    ResultAcknowledgements acknowledgements_;
    bool finished_ = false;
    bool destroyed_ = false;
};

}
