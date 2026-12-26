#include "task/executor.hpp"

#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>

namespace xduckdb::task {

// 同一时刻到期的作业按入队顺序执行。唤醒函数只弱引用队列，不延长 Task 或线程池的生命周期。
struct Executor::Queue {
    using Clock = std::chrono::steady_clock;
    using Key = std::pair<Clock::time_point, std::uint64_t>;
    std::mutex mutex;
    std::condition_variable ready;
    std::map<Key, std::function<void()>> jobs;
    std::uint64_t sequence = 0;
    bool stopping = false;

    // 通知与超时出队竞争同一把锁。只移动原作业，旧通知不能唤醒下一轮，也不会遗留定时作业。
    void wake(Key key)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex);
            auto job = jobs.extract(key);
            if (job.empty()) return;
            job.key() = {Clock::now(), sequence++};
            jobs.insert(std::move(job));
        }
        ready.notify_one();
    }
};

// 启动固定数量的调度线程。线程创建失败时先停止已启动线程，避免构造异常留下可运行后台对象。
Executor::Executor(std::size_t threads) : queue_(std::make_shared<Queue>())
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

// 幂等停止调度器。第一次调用清空未开始作业并 join 全部线程；重复调用时线程 vector 已空，
// 因此仍可安全用于析构和显式 shutdown 两条路径。已出队回调必须自行返回，join 不强杀任务。
void Executor::stop()
{
    // 锁外释放未执行作业。Task 析构可能等待 DuckDB 线程，而它又可能正在通知队列。
    decltype(queue_->jobs) discarded;
    {
        const std::lock_guard<std::mutex> lock(queue_->mutex);
        queue_->stopping = true;
        discarded.swap(queue_->jobs);
    }
    queue_->ready.notify_all();
    discarded.clear();
    for (auto& thread : threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

// 提交一个延迟回调。delay 从提交时刻开始计算；stop 后的作业被丢弃且不抛异常，
// 这是关闭路径的显式合同，调用方不能把“提交成功”理解为停机后仍会执行。
Executor::Wakeup Executor::submit(std::function<void()> job, std::chrono::milliseconds delay)
{
    Wakeup wake;
    {
        const std::lock_guard<std::mutex> lock(queue_->mutex);
        if (queue_->stopping) return {};
        const Queue::Key key{Queue::Clock::now() + delay, queue_->sequence++};
        if (delay.count() > 0) {
            wake = [weak = std::weak_ptr<Queue>(queue_), key] {
                if (auto queue = weak.lock()) queue->wake(key);
            };
        }
        queue_->jobs.emplace(key, std::move(job));
    }
    queue_->ready.notify_one();
    return wake;
}

// 工作线程循环：等待到期作业，取出后在锁外执行。锁外执行保证一个慢 Task 回调不会
// 阻塞其他线程出队、停止或提交新作业；回调自身的资源安全由 Task owner 保证。
void Executor::run()
{
    auto& queue = *queue_;
    while (true) {
        std::unique_lock<std::mutex> lock(queue.mutex);
        // 条件变量等待时允许虚假唤醒；未到期作业继续等待，到期作业在锁外执行，避免阻塞调度线程。
        queue.ready.wait(lock, [&queue] { return queue.stopping || !queue.jobs.empty(); });
        if (queue.stopping) {
            return;
        }
        const auto next = queue.jobs.begin();
        const auto ready_at = next->first.first;
        if (ready_at > Queue::Clock::now()) {
            queue.ready.wait_until(lock, ready_at);
            continue;
        }
        auto job = std::move(next->second);
        queue.jobs.erase(next);
        lock.unlock();
        job();
    }
}

}
