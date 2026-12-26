// 验证多个输入通知和超时共用同一份作业，关闭后迟到的通知不会访问调度器。
#include "task/executor.hpp"

#include <atomic>
#include <future>
#include <stdexcept>

namespace {

using namespace std::chrono_literals;
using xduckdb::task::Executor;

void require(bool success, const char* message)
{
    if (!success) throw std::runtime_error(message);
}

// 唤醒的作业应排在新提交的屏障前，单执行线程保证检查时前面的作业均已返回。
void drain_ready(Executor& executor)
{
    auto done = std::make_shared<std::promise<void>>();
    auto future = done->get_future();
    executor.submit([done] { done->set_value(); }, 0ms);
    future.get();
}

void concurrent_notifications()
{
    std::atomic<int> calls{0};
    Executor executor(1);
    auto wake = executor.submit([&] { ++calls; }, 1h);
    std::thread first(wake);
    std::thread second(wake);
    first.join();
    second.join();
    drain_ready(executor);
    require(calls == 1, "Notifications must advance exactly one job");

    auto next = executor.submit([&] { ++calls; }, 1h);
    wake();
    drain_ready(executor);
    require(calls == 1, "Stale notification woke another job");
    next();
    drain_ready(executor);
    require(calls == 2, "Next job did not wake");
}

void timeout_and_shutdown()
{
    std::atomic<int> calls{0};
    std::function<void()> late;
    {
        std::promise<void> done;
        auto future = done.get_future();
        Executor executor(2);
        auto wake = executor.submit([&] {
            if (++calls == 1) done.set_value();
        }, 1ms);
        future.get();
        wake();
        late = executor.submit([&] { ++calls; }, 1h);
        executor.stop();
        late();
        require(!executor.submit([&] { ++calls; }, 1h), "Stopped executor accepted a job");
    }
    late();
    require(calls == 1, "Job ran more than once or after shutdown");
}

}

int main()
{
    concurrent_notifications();
    timeout_and_shutdown();
}
