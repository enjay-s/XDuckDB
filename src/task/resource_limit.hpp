#pragma once

#include <stdexcept>
#include <string>

namespace xduckdb::task {

class ResourceLimitExceeded : public std::runtime_error {
public:
    enum class Kind { worker_memory, duckdb_memory, duckdb_spill, upstream_memory, upstream_spill };
    using std::runtime_error::runtime_error;
    ResourceLimitExceeded(std::string message, Kind kind)
        : std::runtime_error(message), kind_(kind) {}

    Kind kind() const { return kind_; }

private:
    Kind kind_ = Kind::worker_memory;
};

}
