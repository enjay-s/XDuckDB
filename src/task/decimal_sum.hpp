#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"

namespace xduckdb::task {

class DecimalSum {
public:
    void add(const plan::DecimalPartialPlan& plan, const iceberg::ProjectedRows& rows);
    void add(protocol::Int128 value);
    void combine(const DecimalSum& other);
    void merge_sum(protocol::Int128 sum, std::int64_t count);
    void merge(std::string_view state, bool average);
    void merge(std::string_view page);
    std::optional<std::string> serialize(bool average) const;
    std::optional<protocol::Int128> value(bool average, std::uint8_t precision) const;
    std::string finish(bool partial) const;

private:
    void accumulate(protocol::Int128 value, std::int64_t overflow);

    protocol::Int128 sum_{0, 0};
    std::int64_t overflow_ = 0;
    std::int64_t count_ = 0;
};

}
