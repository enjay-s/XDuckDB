#pragma once

#include "iceberg/parquet_scan.hpp"
#include "plan/fragment.hpp"

namespace xduckdb::task {

// DECIMAL PARTIAL/FINAL 累加器。内部保存未缩放整数、128 位溢出进位和非空计数。
class DecimalSum {
public:
    // 从扫描或远端批次中按 DecimalPartialPlan 累加未缩放值。
    void add(const plan::DecimalPartialPlan& plan, const iceberg::ProjectedRows& rows);
    // 累加单个未缩放 DECIMAL 值。
    void add(protocol::Int128 value);
    // 合并另一个同精度、同刻度累加器的求和、计数和溢出。
    void combine(const DecimalSum& other);
    // 直接合并最终数值和计数，供 pipeline 结果回写使用。
    void merge_sum(protocol::Int128 sum, std::int64_t count);
    // 解码 Trino VARBINARY 聚合状态并合并；average 决定状态是否包含总和与计数。
    void merge(std::string_view state, bool average);
    // 从包含一个 VARBINARY 状态列的 Trino Page 中读取并合并。
    void merge(std::string_view page);
    // 序列化 PARTIAL/FINAL 状态；空累加器在需要聚合结果时返回 nullopt。
    std::optional<std::string> serialize(bool average) const;
    // 按输出精度和刻度还原 DECIMAL 结果。
    std::optional<protocol::Int128> value(bool average, std::uint8_t precision) const;
    // 生成最终 Trino 结果列或 PARTIAL 状态字符串。
    std::string finish(bool partial) const;

private:
    // 累加一个未缩放 128 位值；超过 127 位有符号范围的部分计入 overflow_，避免中间溢出丢失进位。
    void accumulate(protocol::Int128 value, std::int64_t overflow);

    protocol::Int128 sum_{0, 0};
    std::int64_t overflow_ = 0;
    std::int64_t count_ = 0;
};

}
