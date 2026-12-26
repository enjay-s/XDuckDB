#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace xduckdb::task {

// 按 steady_clock 到期时间调度作业。队列容量由调用方的 Task 准入和去重约束。
// 调度器只管理延迟回调的出队和线程生命周期，不拥有 Task、DuckDB 连接或 HTTP 响应。
// 回调必须在其捕获对象的生命周期内自行完成同步或取消；stop() 只保证已出队回调返回。
class Executor {
public:
    using Wakeup = std::function<void()>;

    // 启动固定数量的调度线程；线程在 stop() 前持续等待到期作业。
    explicit Executor(std::size_t threads);
    // 析构等价于先 stop()，等待工作线程退出后再释放调度队列。
    ~Executor();
    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;
    // 作业在调度锁之外执行，执行失败由作业自身收束。
    // delay 小于等于零表示尽快执行；stop 后提交的作业直接丢弃。
    // 延迟作业返回一次性唤醒函数，允许提前出队。立即作业或停止后返回空函数。
    // 多路通知可并发调用同一唤醒函数，作业已出队或调度器已销毁时调用无效。
    Wakeup submit(std::function<void()> job, std::chrono::milliseconds delay);

    // 由生命周期 owner 调用，丢弃尚未开始的作业并 join 已开始的作业，等待其退出。
    void stop();

private:
    // 工作线程主循环：等待到期作业，出队后在锁外执行；stop 后不再取出新的待执行作业。
    void run();

    struct Queue;
    std::shared_ptr<Queue> queue_;
    std::vector<std::thread> threads_;
};

}
