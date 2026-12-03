#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace xduckdb::exchange {

struct ReadResult {
    std::uint64_t token;
    std::uint64_t next_token;
    bool complete;
    std::vector<std::string> pages;
};

class ResultBuffer {
public:
    explicit ResultBuffer(std::size_t max_buffered_bytes);
    bool try_push(std::string page);
    ReadResult read(std::uint64_t token, std::size_t max_bytes);
    void acknowledge(std::uint64_t token);
    void finish();
    void destroy();
    std::size_t buffered_bytes() const;
    std::uint64_t first_token() const;

private:
    void acknowledge_locked(std::uint64_t token);

    mutable std::mutex mutex_;
    const std::size_t limit_;
    std::deque<std::string> pages_;
    std::uint64_t first_token_ = 0;
    std::size_t bytes_ = 0;
    bool finished_ = false;
    bool destroyed_ = false;
};

}
