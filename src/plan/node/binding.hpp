#pragma once

#include "plan/fragment.hpp"
#include "plan/symbols.hpp"
#include "protocol/task_update.hpp"

#include <algorithm>
#include <array>
#include <memory>

namespace xduckdb::plan::detail {

using namespace duckdb_yyjson;
using namespace protocol::json;
using protocol::max_bigint_channels;
using protocol::max_output_partitions;

// 节点绑定共享同一份 Fragment JSON。所有 yyjson_val 视图只在 decode_bigint_scan_plan()
// 的解码调用内有效，不得跨 TaskUpdate 保存。输出布局和分区由 Fragment 入口统一检查。
std::vector<std::uint32_t> output_buckets(yyjson_val* scheme);
// 读取 HASH 分区的通道列表，并按已绑定输出布局把符号映射为物理通道。
// 缺失、重复或越界通道会抛出解码错误，由 Task 创建路径转成 HTTP 400。
std::vector<std::size_t> hash_channels(yyjson_val* partitioning, const std::vector<ScanSymbol>& layout);
// 绑定排序键的输出通道、方向和 NULL 顺序；顺序必须与 Trino 计划声明完全一致。
std::vector<SortKey> sort_keys(yyjson_val* node, const std::vector<ScanSymbol>& layout);
// 若 node 是 RemoteSource，则绑定投影、排序、合并或 TopN 合同，并把 node 移动到其来源节点。
// 返回 nullopt 表示当前节点不是可识别的 RemoteSource；永久结构错误直接抛出。
std::optional<RemoteProjectionPlan> remote_projection(yyjson_val*& node, const std::vector<ScanSymbol>& layout);
// 绑定多路 Exchange 输入。keys 是父节点可见的连接键布局，allow_nested 控制是否接受
// 嵌套在 Join/Aggregation 下的 Exchange。返回值是按 Exchange 输出顺序排列的符号通道。
std::vector<ScanSymbol> bind_multi_source_exchange(BigintScanPlan& plan, yyjson_val* root, yyjson_val* exchange,
                                                  const std::vector<ScanSymbol>& keys, std::string_view catalog_id,
                                                  bool allow_nested);
// 绑定要求完整分区的窗口节点。nullopt 表示该节点不是受支持窗口；不支持的函数或帧抛错。
std::optional<BigintScanPlan> bind_window(yyjson_val* fragment, yyjson_val* node, const std::vector<ScanSymbol>& layout);
// 绑定 TopN 的排序键、行数和输出通道。调用方已确认节点类型，函数负责校验 LIMIT 与排序合同。
BigintScanPlan decode_top_n(yyjson_val* root, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            std::string_view catalog_id);
// 绑定普通或经 GATHER 的 LIMIT。output_names 用于解析输出表达式中的符号名称。
BigintScanPlan decode_limit(yyjson_val* fragment, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            const std::vector<std::string_view>& output_names, std::string_view catalog_id);

// 只读定位 Iceberg TableScan 中的 Catalog 句柄和表身份。catalog_id 必须与部署授权一致，
// row_limit 仅用于可安全下推的 LIMIT 计划。返回的 JSON 指针仍归 Fragment 文档所有。
yyjson_val* read_only_iceberg_handle(yyjson_val* scan, std::string_view catalog_id,
                                     std::optional<std::uint64_t> row_limit = {});
// 把扫描谓词转换为可下推域。columns 是已绑定的投影列，inputs 是扫描输出符号布局。
// 无法安全下推的谓词保留给表达式执行器，不在这里伪造为扫描域。
ScanDomain decode_scan_domain(yyjson_val* item, const std::vector<iceberg::ColumnProjection>& columns,
                              const std::vector<ScanSymbol>& inputs);
// 在聚合扫描入口绑定分组键、聚合参数和扫描约束，并返回聚合后的输出符号布局。
std::vector<ScanSymbol> bind_aggregate_scan(BigintScanPlan& plan, yyjson_val* root, yyjson_val* scan,
                                           std::string_view catalog_id);
// 绑定 TableScan 到 Iceberg 字段、分区规范、谓词和投影。plan 携带父级已确定的操作与交换信息，
// 函数返回追加扫描绑定后的计划；失败时不提交半绑定结果给 Task。
BigintScanPlan bind_scan(BigintScanPlan plan, yyjson_val* root, yyjson_val* scan,
                         const std::vector<ScanSymbol>& layout, const std::vector<std::string_view>& output,
                         std::string_view catalog_id);

// 读取 Join 输出列符号，顺序对应 Trino Join 节点声明的输出布局。
std::vector<ScanSymbol> join_outputs(yyjson_val* join);
// 绑定 Join 侧 Exchange 布局和连接键。distinct 用于去重/半连接路径的附加通道校验。
std::vector<ScanSymbol> join_exchange_layout(yyjson_val* node, const std::vector<ScanSymbol>& join_keys,
                                           bool distinct = false);
// 将每路输入绑定到对应计划节点，匹配谓词可读取左右输入的全部通道。
// depth 限制递归 Join 深度，residual 承载无法由专用 Join 条件消费的剩余谓词。
void bind_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* join,
               const std::vector<ScanSymbol>& outputs, std::string_view catalog_id, unsigned depth = 0,
               yyjson_val* residual = nullptr);
// 绑定 NULL-aware NOT IN 反连接的特殊语义，包括 NULL 传播和广播右输入约束。
std::vector<ScanSymbol> bind_null_aware_anti_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* node,
                                                 yyjson_val* predicate, std::string_view catalog_id);

// 返回聚合节点的输出符号。partial 选择 PARTIAL 状态布局或 FINAL 结果布局。
std::vector<ScanSymbol> aggregate_outputs(yyjson_val* node, bool partial);
// 绑定分组聚合。scan_only 用于只识别扫描侧预聚合，force_grouped 禁止降级到简单状态路径。
// nullopt 表示调用方应继续尝试其他节点形态；签名或类型已识别但不支持时必须抛错。
std::optional<BigintScanPlan> decode_grouped_aggregation(yyjson_val* root, yyjson_val* node,
                                                        const std::vector<ScanSymbol>& outputs, std::string_view catalog_id,
                                                        bool allow_nested = true, bool scan_only = false,
                                                        bool force_grouped = false);
// 绑定 DECIMAL SUM 的精确输入、结果精度和可选过滤，输出符号由调用方加入布局。
std::optional<BigintScanPlan> decode_decimal_sum(yyjson_val* root, yyjson_val* node, ScanSymbol output,
                                                std::string_view catalog_id);
// 绑定 BIGINT 聚合或其扫描下推形态。scan/output 既是输入 JSON 引用，也会按已识别计划调整；
// operation 是出参，bucket/hash_channel 描述 HASH 分区合同，typed_projection 控制类型投影。
std::optional<BigintScanPlan> bind_bigint_aggregation(yyjson_val* root, yyjson_val*& scan,
                                                     std::vector<std::string_view>& output,
                                                     BigintScanPlan::Operation& operation,
                                                     const std::vector<std::uint32_t>& buckets,
                                                     std::size_t hash_channel, bool typed_projection);

}
