#pragma once

#include "iceberg/projection.hpp"
#include "iceberg/split.hpp"
#include "plan/expression/model.hpp"
#include "protocol/bigint_page.hpp"

#include <unordered_map>

namespace xduckdb::plan {

using protocol::BlockType;
using protocol::Scalar;

// Join 的一侧输入绑定。fragment 是已复制的 producer Fragment ID，用于匹配 RemoteSplit 的 producer Stage；
// width/layout 用于校验远端 Trino Page 的物理列顺序。字符串均归 BigintScanPlan 所有。
struct JoinInput {
    std::string node;
    std::string fragment;
    std::size_t width;
    std::vector<std::size_t> keys;
    std::vector<BlockType> layout;
    bool distinct = false;
    bool broadcast = false;
    // keys/layout 均为已复制的输出通道和物理 Block 类型；执行层不得再访问 Fragment JSON。
};

// 一个已绑定的等值 Join。projection 是输出通道映射，filter/match_filter 保存剩余谓词。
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

// DECIMAL PARTIAL 聚合的输入表达式、剩余过滤和可下推扫描约束。
struct DecimalPartialPlan {
    ScalarExpression value;
    std::optional<ScalarExpression> filter;
    std::vector<ScanDomain> constraints;
};

// 排序键；NULL 顺序必须与 Trino 计划声明一致。
struct SortKey {
    std::size_t channel;
    bool descending;
    bool nulls_first;
    bool operator==(const SortKey& other) const
    {
        return channel == other.channel && descending == other.descending && nulls_first == other.nulls_first;
    }
};

// RemoteSource 的投影、排序、合并或 TopN 计划。
struct RemoteProjectionPlan {
    enum class Mode { pass, sort, merge, top_n };
    Mode mode;
    std::vector<std::string> fragments;
    std::vector<BlockType> layout;
    std::vector<SortKey> ordering;
    std::vector<std::size_t> output_channels;
    std::size_t top_count = 0;
};

// 分组聚合计划，覆盖 PARTIAL/FINAL、聚合函数、键表达式和输出投影。
struct GroupedAggregationPlan {
    struct Aggregate {
        // 聚合身份决定状态布局、精度规则和执行路径；未知 Kind 不能按名称猜测。
        enum class Kind { sum_decimal, avg_decimal, count, sum_bigint, min, max, bool_or };
        Kind kind;
        std::optional<ScalarExpression> input;
        std::uint8_t precision;
        BlockType result_block = BlockType::long_array;
        bool short_decimal_input = false;
    };
    struct Output {
        // 输出通道类型；expression 为空表示直通 channel，非空表达式负责类型转换和最终投影。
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

// 多路远端输入中的一个来源，可携带分支投影和局部/最终聚合绑定。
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
    // type 是输出通道的 Trino Page Block 类型；expression 为空表示直接引用输入通道。
    // 表达式已在绑定阶段复制常量和通道编号，计划对象不持有 JSON 视图。
    BlockType type;
    std::optional<ScalarExpression> expression;
};

// 窗口函数计划。当前合同要求 Task 收到完整窗口分区。
struct WindowPlan {
    std::string sql;
    std::vector<BlockType> input_layout;
    std::vector<BlockType> layout;
    std::vector<ProjectionBinding> output;
    std::optional<ScalarExpression> filter;
};

// Trino PlanFragment 在本 Worker 中的可执行绑定模型。
// 名称保留 BigintScan 历史命名；它也承载 Join、聚合、窗口和集合运算计划。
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
    // 所有字符串、常量、精度、刻度、通道和类型枚举都归本结构所有；
    // decode_bigint_scan_plan() 返回后，yyjson document 和原始 HTTP body 均可释放。
};

using PartitionValues = std::unordered_map<std::int32_t, Scalar>;

// 用 Fragment 中该 spec 的字段顺序将 split 的单值 Block 绑定到 Iceberg 字段 ID
// （field ID）。
// 返回值只包含已经复制的分区标量，可跨 split 生命周期保存。spec、Block 布局或
// 固定分区约束不匹配时抛出 invalid_argument 绑定错误，调用方必须把该 split 判定为不可接受。
PartitionValues bind_partition_values(const BigintScanPlan& plan, const iceberg::Split& split);

// 绑定根算子、输入节点、输出布局与分区。输入是 TaskUpdate 中拥有独立存储的
// Fragment JSON；返回的 BigintScanPlan 复制全部字符串和标量，不保留 JSON 指针。
// JSON/合同错误抛出 invalid_argument，已识别但未实现的形态抛出 UnsupportedFragment。
BigintScanPlan decode_bigint_scan_plan(std::string_view fragment, std::string_view catalog_id);

}
