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
    // 已确认前缀累计回收的字节数；时间范围只覆盖首次到末次 ACK，不表示消费者处理耗时。
    std::uint64_t bytes = 0;
    std::optional<std::chrono::steady_clock::time_point> first;
    std::optional<std::chrono::steady_clock::time_point> last;
};

// 单个分区的有序页缓冲。token 是单调消费位置，读取和显式 ACK 都可以推进连续前缀。
class ResultBuffer {
public:
    // max_buffered_bytes 是未确认页的硬预算，必须为正数；单页超过预算或总空间不足时按背压/协议错误处理。
    explicit ResultBuffer(std::size_t max_buffered_bytes);

    // 入队一页。false 表示已发布但未确认的页占满额度；调用方保留原页，待消费者确认后重试。
    bool try_push(std::string page);

    // 读取也会确认 token 之前的页。返回值拥有页副本，第一张完整页允许超过 max_bytes。
    // token 位于已回收位置时返回未完成空页；token 超过已发布范围时抛出协议错误。
    ReadResult read(std::uint64_t token, std::size_t max_bytes);
    // 确认 token 之前的所有页并回收其字节和 deque 存储。
    void acknowledge(std::uint64_t token);

    // 停止生产，已发布的页继续可读。destroy 会立即释放缓冲中的页。
    void finish();
    // Task 终止时立即释放全部缓冲，不等待消费者确认；调用方必须保证没有并发读取或 ACK。
    void destroy();
    // 当前仍保留的未确认页字节数。
    std::size_t buffered_bytes() const;
    // 下一个仍可读取的 token；已确认前缀会推进该值。
    std::uint64_t first_token() const;
    // 返回确认字节数和首尾确认时间，供 exchange-timing 诊断使用。
    ResultAcknowledgements acknowledgements() const;

private:
    // 调用方必须持有 mutex_。推进 token 水位、回收连续页并记录 ACK 时序；越界 token 抛协议异常。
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
