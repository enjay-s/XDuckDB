#pragma once

#include "iceberg/projection.hpp"
#include "iceberg/split.hpp"
#include "plan/expression/model.hpp"
#include "protocol/bigint_page.hpp"

#include <unordered_map>

namespace xduckdb::plan {

using protocol::BlockType;
using protocol::Scalar;

struct JoinInput {
    std::string node;
    std::string fragment;
    std::size_t width;
    std::vector<std::size_t> keys;
    std::vector<BlockType> layout;
    bool distinct = false;
    bool broadcast = false;
};

struct BigintJoinPlan {
    enum class Kind { inner, left, right, full };

    JoinInput left;
    JoinInput right;
    // 输出通道依次指向拼接后的左右输入。
    std::vector<std::size_t> projection;
    Kind kind = Kind::inner;
    std::optional<ScalarExpression> filter;
    bool null_aware_anti = false;
    std::optional<ScalarExpression> match_filter;
    bool previous_output_on_right = false;
};

struct DecimalPartialPlan {
    ScalarExpression value;
    std::optional<ScalarExpression> filter;
    std::vector<ScanDomain> constraints;
};

struct SortKey {
    std::size_t channel;
    bool descending;
    bool nulls_first;
    bool operator==(const SortKey& other) const
    {
        return channel == other.channel && descending == other.descending && nulls_first == other.nulls_first;
    }
};

struct RemoteProjectionPlan {
    enum class Mode { pass, sort, merge, top_n };
    Mode mode;
    std::vector<std::string> fragments;
    std::vector<BlockType> layout;
    std::vector<SortKey> ordering;
    std::vector<std::size_t> output_channels;
    std::size_t top_count = 0;
};

struct GroupedAggregationPlan {
    struct Aggregate {
        enum class Kind { sum_decimal, avg_decimal, count, sum_bigint, min, max, bool_or };
        Kind kind;
        std::optional<ScalarExpression> input;
        std::uint8_t precision;
        BlockType result_block = BlockType::long_array;
        bool short_decimal_input = false;
    };
    struct Output {
        BlockType type;
        std::size_t channel;
        std::optional<ScalarExpression> expression;
    };
    bool partial;
    std::vector<BlockType> input_layout;
    std::vector<BlockType> keys;
    std::vector<std::size_t> key_channels;
    std::vector<Aggregate> aggregates;
    std::vector<Output> outputs;
    std::optional<ScalarExpression> filter;
    std::vector<ScanDomain> constraints;
    std::vector<std::optional<ScalarExpression>> key_expressions;
    std::optional<ScalarExpression> output_filter;
    bool raw_input = false;
};

struct GroupedRemoteInput {
    struct LocalAggregation {
        GroupedAggregationPlan final;
        GroupedAggregationPlan partial;
    };
    std::string node;
    std::vector<std::string> fragments;
    protocol::PageProjection projection;
    std::optional<LocalAggregation> aggregation;
};

struct ProjectionBinding {
    BlockType type;
    std::optional<ScalarExpression> expression;
};

struct WindowPlan {
    std::string sql;
    std::vector<BlockType> input_layout;
    std::vector<BlockType> layout;
    std::vector<ProjectionBinding> output;
    std::optional<ScalarExpression> filter;
};

struct BigintScanPlan {
    enum class Operation { scan, partial_sum, final_sum, partial_distinct, final_distinct, partial_group_sum,
                           final_group_sum, join, partial_decimal_sum, final_decimal_sum };
    std::string source;
    std::vector<iceberg::ColumnProjection> columns;
    Operation operation = Operation::scan;
    std::string remote_fragment;
    std::vector<std::uint32_t> buckets;
    std::optional<iceberg::ColumnComparison> predicate;
    std::size_t hash_channel = 0;
    std::vector<BigintJoinPlan> joins;
    bool typed_projection = false;
    std::unordered_map<std::uint32_t, std::vector<iceberg::ColumnProjection>> partition_specs;
    std::unordered_map<std::int32_t, Scalar> partition_constraints;
    std::optional<DecimalPartialPlan> decimal_partial;
    std::vector<std::size_t> hash_channels;
    std::optional<RemoteProjectionPlan> remote_projection;
    bool round_robin = false;
    std::optional<GroupedAggregationPlan> grouped_aggregation;
    std::vector<GroupedRemoteInput> grouped_remote_inputs;
    bool broadcast = false;
    std::optional<iceberg::LikePredicate> like;
    std::optional<GroupedAggregationPlan> upstream_aggregation;
    std::optional<ScalarExpression> scan_filter;
    std::vector<ScanDomain> scan_constraints;
    std::vector<std::size_t> scan_output;
    std::optional<RemoteProjectionPlan> top_n_after_aggregation;
    std::vector<std::vector<ExpressionConstant>> constant_rows;
    bool aggregate_join_right = false;
    std::vector<ProjectionBinding> join_input_projection;
    std::vector<ProjectionBinding> output_projection;
    std::vector<ProjectionBinding> scan_projection;
    std::optional<GroupedAggregationPlan> intermediate_aggregation;
    std::optional<GroupedAggregationPlan> finalize_local_aggregation;
    std::optional<WindowPlan> window;
    std::optional<std::uint64_t> row_limit;
};

using PartitionValues = std::unordered_map<std::int32_t, Scalar>;

// 用 Fragment 中该 spec 的字段顺序将 split 的单值 Block 绑定到 Iceberg 字段 ID。
// spec、Block 布局或固定分区约束不匹配时，拒绝读取该 split。
PartitionValues bind_partition_values(const BigintScanPlan& plan, const iceberg::Split& split);

// 绑定根算子、输入节点、输出布局与分区。未支持的布局或算子形态在创建 Task 时失败。
BigintScanPlan decode_bigint_scan_plan(std::string_view fragment, std::string_view catalog_id);

}
