#pragma once

#include <stdexcept>

namespace xduckdb::task {

class ResourceLimitExceeded : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

}
