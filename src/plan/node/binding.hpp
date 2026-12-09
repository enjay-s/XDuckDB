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

// 节点绑定共享 Fragment 的 JSON。输出布局和分区由入口统一检查。
std::vector<std::uint32_t> output_buckets(yyjson_val* scheme);
std::vector<std::size_t> hash_channels(yyjson_val* partitioning, const std::vector<ScanSymbol>& layout);
std::vector<SortKey> sort_keys(yyjson_val* node, const std::vector<ScanSymbol>& layout);
// 成功时将 node 定位到提供输入的 RemoteSource。
std::optional<RemoteProjectionPlan> remote_projection(yyjson_val*& node, const std::vector<ScanSymbol>& layout);
std::vector<ScanSymbol> bind_multi_source_exchange(BigintScanPlan& plan, yyjson_val* root, yyjson_val* exchange,
                                                  const std::vector<ScanSymbol>& keys, std::string_view catalog_id,
                                                  bool allow_nested);
std::optional<BigintScanPlan> bind_window(yyjson_val* fragment, yyjson_val* node, const std::vector<ScanSymbol>& layout);
BigintScanPlan decode_top_n(yyjson_val* root, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            std::string_view catalog_id);
BigintScanPlan decode_limit(yyjson_val* fragment, yyjson_val* node, const std::vector<ScanSymbol>& outputs,
                            const std::vector<std::string_view>& output_names, std::string_view catalog_id);

yyjson_val* read_only_iceberg_handle(yyjson_val* scan, std::string_view catalog_id,
                                     std::optional<std::uint64_t> row_limit = {});
ScanDomain decode_scan_domain(yyjson_val* item, const std::vector<iceberg::ColumnProjection>& columns,
                              const std::vector<ScanSymbol>& inputs);
std::vector<ScanSymbol> bind_aggregate_scan(BigintScanPlan& plan, yyjson_val* root, yyjson_val* scan,
                                           std::string_view catalog_id);
BigintScanPlan bind_scan(BigintScanPlan plan, yyjson_val* root, yyjson_val* scan,
                         const std::vector<ScanSymbol>& layout, const std::vector<std::string_view>& output,
                         std::string_view catalog_id);

std::vector<ScanSymbol> join_outputs(yyjson_val* join);
std::vector<ScanSymbol> join_exchange_layout(yyjson_val* node, const std::vector<ScanSymbol>& join_keys,
                                           bool distinct = false);
// 将每路输入绑定到对应计划节点，匹配谓词可读取左右输入的全部通道。
void bind_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* join,
               const std::vector<ScanSymbol>& outputs, std::string_view catalog_id, unsigned depth = 0,
               yyjson_val* residual = nullptr);
std::vector<ScanSymbol> bind_null_aware_anti_join(BigintScanPlan& plan, yyjson_val* root, yyjson_val* node,
                                                 yyjson_val* predicate, std::string_view catalog_id);

std::vector<ScanSymbol> aggregate_outputs(yyjson_val* node, bool partial);
std::optional<BigintScanPlan> decode_grouped_aggregation(yyjson_val* root, yyjson_val* node,
                                                        const std::vector<ScanSymbol>& outputs, std::string_view catalog_id,
                                                        bool allow_nested = true, bool scan_only = false,
                                                        bool force_grouped = false);
std::optional<BigintScanPlan> decode_decimal_sum(yyjson_val* root, yyjson_val* node, ScanSymbol output,
                                                std::string_view catalog_id);
std::optional<BigintScanPlan> bind_bigint_aggregation(yyjson_val* root, yyjson_val*& scan,
                                                     std::vector<std::string_view>& output,
                                                     BigintScanPlan::Operation& operation,
                                                     const std::vector<std::uint32_t>& buckets,
                                                     std::size_t hash_channel, bool typed_projection);

}
