#include "task/executor.hpp"

namespace xduckdb::task {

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

Executor::~Executor()
{
    stop();
}

void Executor::stop()
{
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
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        jobs_.emplace(std::chrono::steady_clock::now() + delay, std::move(job));
    }
    ready_.notify_one();
}

void Executor::run()
{
    while (true) {
        std::unique_lock<std::mutex> lock(mutex_);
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
