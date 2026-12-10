#pragma once

#include "exchange/result_buffer.hpp"
#include "protocol/task_update.hpp"

#include <array>
#include <optional>

namespace xduckdb::exchange {

// 由 Task 锁串行保护。每页只保存一份，所有消费者从 token 0 开始。
class BroadcastBuffer {
public:
    // 创建共享广播页存储；limit 是所有消费者共同保留页的字节上限，必须为正数。
    explicit BroadcastBuffer(std::size_t limit);

    // 校验新增输出缓冲配置是否符合广播合同；不修改消费者状态。
    void validate_update(const protocol::OutputBuffers& buffers) const;
    // 在 Task 锁保护下登记或推进版本化消费者集合。
    void configure(const protocol::OutputBuffers& buffers);
    // 判断指定分区消费者是否已经登记。
    bool has_consumer(std::uint32_t id) const;

    // 仅在入队时取得 page 的所有权。容量不足时返回 false，调用方继续持有原页。
    bool push(std::string& page);
    // 从指定消费者的 token 读取页；读取同时推进该消费者的确认位置。
    ReadResult read(std::uint32_t id, std::uint64_t token, std::size_t max_bytes);
    // 确认某消费者的页前缀；回收只在所有消费者都越过该前缀后发生。
    void acknowledge(std::uint32_t id, std::uint64_t token);
    // 关闭一个消费者，使其不再阻塞共享页回收。
    void close(std::uint32_t id);
    // 标记广播生产结束；已发布页仍可被未关闭消费者读取。
    void finish();
    // Task 失败或取消时丢弃所有消费者状态和页。
    void abort();
    // 是否仍可登记迟到的输出缓冲版本。
    bool can_add_buffers() const;

    // 最终消费者配置已经到达，且所有已登记消费者均已关闭。
    bool drained() const;
    std::size_t buffered_bytes() const { return bytes_; }

private:
    struct Consumer {
        // 该消费者下一次应读取的 token；ACK 只推进自己的位置，不直接删除共享页。
        std::uint64_t token = 0;
        // 关闭后不再参与全局回收水位，也不能继续读取或 ACK。
        bool closed = false;
    };
    // 按 id 获取消费者状态；未知 id 抛 out_of_range。重放旧配置时允许懒登记已确认的新消费者。
    Consumer& consumer(std::uint32_t id);
    // 回收所有未关闭消费者都已越过的连续页前缀；最终配置未到达前不释放，关闭消费者不再阻挡水位。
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
