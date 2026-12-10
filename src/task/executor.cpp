#include "task/executor.hpp"

namespace xduckdb::task {

// 启动固定数量的调度线程。线程创建失败时先停止已启动线程，避免构造异常留下可运行后台对象。
Executor::Executor(std::size_t threads)
{
    try {
        for (std::size_t index = 0; index < threads; ++index) {
            threads_.emplace_back([this] { run(); });
        }
    } catch (...) {
        stop();
        throw;
    }
}

// 析构必须同步停止线程；即使调用方遗漏显式 stop，也不能让线程继续访问正在销毁的 Task。
Executor::~Executor()
{
    stop();
}

void Executor::stop()
{
    // 先置停止标志并清空未开始作业，再 join 线程；正在执行的作业不能在其函数返回前销毁 Task 资源。
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        jobs_.clear();
    }
    ready_.notify_all();
    for (auto& thread : threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

void Executor::submit(std::function<void()> job, std::chrono::milliseconds delay)
{
    // 作业按到期时间放入有序 multimap。停止后的提交静默丢弃，调用方需在 shutdown 合同中接受未执行工作。
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        jobs_.emplace(std::chrono::steady_clock::now() + delay, std::move(job));
    }
    ready_.notify_one();
}

// 工作线程循环：等待到期作业，取出后在锁外执行。锁外执行保证一个慢 Task 回调不会
// 阻塞其他线程出队、停止或提交新作业；回调自身的资源安全由 Task owner 保证。
void Executor::run()
{
    while (true) {
        std::unique_lock<std::mutex> lock(mutex_);
        // 条件变量等待时允许虚假唤醒；未到期作业继续等待，到期作业在锁外执行，避免阻塞调度线程。
        ready_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
        if (stopping_) {
            return;
        }
        const auto next = jobs_.begin();
        const auto ready_at = next->first;
        if (ready_at > std::chrono::steady_clock::now()) {
            ready_.wait_until(lock, ready_at);
            continue;
        }
        auto job = std::move(next->second);
        jobs_.erase(next);
        lock.unlock();
        job();
    }
}

}
