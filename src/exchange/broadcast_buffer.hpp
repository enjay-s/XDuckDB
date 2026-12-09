#pragma once

#include "exchange/result_buffer.hpp"
#include "protocol/task_update.hpp"

#include <array>
#include <optional>

namespace xduckdb::exchange {

// 由 Task 锁串行保护。每页只保存一份，所有消费者从 token 0 开始。
class BroadcastBuffer {
public:
    explicit BroadcastBuffer(std::size_t limit);

    // 调用方先校验，再在同一 Task 锁下提交版本化配置。
    void validate_update(const protocol::OutputBuffers& buffers) const;
    void configure(const protocol::OutputBuffers& buffers);
    bool has_consumer(std::uint32_t id) const;

    // 仅在入队时取得 page 的所有权。容量不足时返回 false，调用方继续持有原页。
    bool push(std::string& page);
    ReadResult read(std::uint32_t id, std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint32_t id, std::uint64_t token);
    void close(std::uint32_t id);
    void finish();
    void abort();
    bool can_add_buffers() const;

    // 最终消费者配置已经到达，且所有已登记消费者均已关闭。
    bool drained() const;
    std::size_t buffered_bytes() const { return bytes_; }

private:
    struct Consumer {
        std::uint64_t token = 0;
        bool closed = false;
    };
    Consumer& consumer(std::uint32_t id);
    void reclaim();

    const std::size_t limit_;
    std::optional<protocol::OutputBuffers> config_;
    std::array<std::optional<Consumer>, protocol::max_output_partitions> consumers_{};
    std::deque<std::string> pages_;
    std::uint64_t base_ = 0;
    std::uint64_t end_ = 0;
    std::size_t bytes_ = 0;
    bool finished_ = false;
    bool aborted_ = false;
};

}
