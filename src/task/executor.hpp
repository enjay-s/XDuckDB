#pragma once

#include <condition_variable>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace xduckdb::task {

// 调用方为每个已准入 Task 最多放一个作业。作业每次推进一个扫描步。
class Executor {
public:
    explicit Executor(std::size_t threads);
    ~Executor();
    void submit(std::function<void()> job, std::chrono::milliseconds delay);

private:
    void run();
    void stop();

    std::mutex mutex_;
    std::condition_variable ready_;
    std::multimap<std::chrono::steady_clock::time_point, std::function<void()>> jobs_;
    bool stopping_ = false;
    std::vector<std::thread> threads_;
};

}
