# 计划分类与扩展地图

本文按表达式、函数、运算符、数据类型、计划节点和执行 lowering 六个 owner 总结 DuckWorker 的计划绑定边界。它是新能力落地时的分类入口，不替代 [TaskUpdate 与计划解析合同](plan-parsing.md) 的完整调用链，也不复制 [计划能力矩阵](capability-matrix.md) 的逐项状态。

函数和运算符的逐字 Trino `functionId` 与源码锚点由 [functionId 精确签名合同](function-signatures.md) 冻结；分类图负责定位 owner，签名页负责防漂移。

## 分类原则

Trino 的 `PlanFragment` 同时包含协议 JSON、逻辑计划语义、函数签名、物理布局和执行提示。DuckWorker 不建立一个按名称吞掉全部 JSON 的 `PlanParser`，而是让每一层只回答一个问题。

| 层 | 回答的问题 | 长期产物 | 禁止事项 |
|---|---|---|---|
| 协议解码 | HTTP body 和 `TaskUpdateRequest` 是否形状合法 | 自有 `TaskUpdate`、复制后的 Fragment/split 字符串 | 不解释节点是否支持 |
| 符号与布局 | JSON symbol 对应哪个输入通道和 Trino 类型 | `ScanSymbol`、通道编号、输出布局 | 不按数组位置猜测符号 |
| 节点绑定 | PlanNode 的嵌套和分区合同是否可执行 | `BigintScanPlan` 子结构 | 不把未验证节点降级成近似 SQL |
| 表达式绑定 | 表达式树能否映射到内部 `ScalarExpression` | 自有表达式和常量副本 | 不保存 `yyjson_val*` 或类型 `string_view` |
| 函数绑定 | functionId、签名、参数和阶段是否精确匹配 | 函数 Kind、精度和状态合同 | 不因 DuckDB 同名就兼容 |
| 运算符绑定 | `$operator$...` 的类型和 DECIMAL 公式是否一致 | 运算 Op、shift、precision/scale | 不忽略 Trino 精度公式 |
| 类型映射 | Trino 逻辑类型、Iceberg 类型和 Page Block 如何对应 | `ColumnProjection`、`BlockType` | 不把共享 Block 当成相同逻辑类型 |
| 执行 lowering | 已绑定计划由哪条 C++/DuckDB 路径执行 | pipeline、专用算子、Page 输出 | 不在执行期重新猜 JSON 语义 |

## 协议 `@type` 标签字典

`@type` 是 Trino Jackson 多态序列化标签，不是 DuckWorker 的能力注册表。下表列出当前源码精确识别的标签；同名节点是否可执行仍取决于上层布局、签名、阶段和物理 Exchange 合同。

| 分类 | 精确标签 | 当前归属 |
|---|---|---|
| Fragment 根节点 | `output`、`limit`、`topN`、`assignUniqueId`、`project`、`filter`、`join`、`aggregation`、`window`、`values`、`sort`、`tableScan` | [`fragment.cpp`](../src/plan/fragment.cpp) 与 [`src/plan/node`](../src/plan/node) |
| 远程和交换节点 | `remoteSource`、`exchange` | RemoteSource 投影、LOCAL exchange、REPARTITION/REPLICATE/GATHER 与 Direct Exchange 输入 |
| 表达式和常量 | `reference`、`constant`、`call`、`row` | [`expression/parser.cpp`](../src/plan/expression/parser.cpp)、函数层和聚合参数绑定 |
| 排序域值 | `sortable` | TableScan 排序域、partition/domain 值的类型与编码校验 |
| 分区句柄 | `system:io.trino.sql.planner.SystemPartitioningHandle` | Window 本地分区函数、FIXED/HASH 布局和输出分区校验 |
| Split 协议 | `system:io.trino.split.RemoteSplit`、`direct` | [`task_update.cpp`](../src/protocol/task_update.cpp) 的 RemoteSplit 和 Direct Exchange 解码 |
| Iceberg 凭据 | `iceberg:io.trino.plugin.iceberg.IcebergTableCredentials` | TableCredentials/extraCredentials 形状和只读 Catalog 身份校验 |
| 输出缓冲 | `pipelined` | [`decode_output_buffers()`](../src/protocol/task_update.cpp) 的 OutputBuffers 合同 |

新增 `@type` 分支时，必须同时更新本表和对应分类章节，并补接受、拒绝或真实 Fragment 回放测试。仅在源码中增加字符串判断而不说明语义、所有权和测试边界，不能视为企业级合同闭合。

## 调用链与代码 owner

```text
POST /v1/task/{taskId}
  src/server/local_worker.cpp
    -> src/protocol/task_update.cpp
    -> src/plan/fragment.cpp::decode_bigint_scan_plan()
         -> src/plan/node/*
         -> src/plan/expression/parser.cpp
              -> src/plan/function/scalar.cpp
              -> src/plan/operator/binary.cpp
              -> src/plan/type/mapping.cpp
         -> src/plan/function/aggregate.cpp
    -> src/task/* 与 src/engine/*
    -> src/protocol/bigint_page.cpp
```

## 表达式 Expression

表达式入口是 [`decode_expression()`](../src/plan/expression/parser.cpp)，长期模型是 [`ScalarExpression`](../src/plan/expression/model.hpp)。

当前分类包括：

- 输入列引用 `reference`：通过 `numeric_channel()` 绑定到当前布局通道。
- 常量 `constant`：数值和 DECIMAL 转成未缩放整数，VARCHAR 复制字符串，NULL 使用 `monostate`。
- 逻辑表达式 `AND`、`OR`、`NOT`：保留三值逻辑，`UNKNOWN` 不在执行模型中作为独立值保存。
- 条件表达式：`IS NULL`、`IN`、`SEARCHED CASE`、`COALESCE`。
- 转换和字符串：`CAST`、`LIKE`、`SUBSTRING`。
- 标量函数和运算符：委托给函数层或运算符层。

`ProjectionScope` 只在一次绑定调用内穿透连续 Project assignment。它持有 Fragment JSON 中的 `yyjson_val*` 和上游 scope 指针，不能进入 `BigintScanPlan`。返回的 `ScalarExpression` 只保存通道、枚举、精度、shift 和常量副本。

扩展表达式时先取得真实 Fragment，再补三类测试。接受用例覆盖 NULL 和类型边界，拒绝用例覆盖深度、参数数量、声明类型不一致和未实现 `@type`，执行用例使用 Java/Trino Page 或 TPC-H 差分确认结果。

## 函数 Function

函数分成标量函数和聚合函数，不使用统一名称注册表。

### 标量函数

[`decode_scalar_call()`](../src/plan/function/scalar.cpp) 校验：

- `catalogHandle` 必须是 `system:normal:system`。
- `functionKind` 必须是 `SCALAR`。
- function name、完整 functionId、返回类型和参数类型必须同时匹配。
- 参数递归绑定为内部表达式。

当前白名单包括 `$not`、`$like`、`year(date)`、`substring(varchar,bigint,bigint)`、BIGINT `least/greatest` 和 `$divide_round_to_scale`。二元算术和比较不在这里猜测，而是进入运算符层。

[`like_filter()`](../src/plan/function/scalar.cpp) 会把可安全下推的 VARCHAR 列 LIKE 转成 `LikeFilter`。它完整校验 Trino `LikePattern` 二进制长度、escape 编码和转义位置；模式和 escape 均复制到长期计划。

### 聚合函数

[`aggregate_call()`](../src/plan/function/aggregate.cpp) 校验聚合身份、参数数量、`distinct`、`filter`、`mask` 和 `orderingScheme`。当前支持 `count`、BIGINT `sum`、DECIMAL `sum/avg`、`bool_or` 和固定宽度 `min/max`。

`partial` 参数决定当前节点是原始参数还是状态列。DECIMAL `sum/avg` 的 PARTIAL 状态在 Trino 协议中是 VARBINARY，FINAL 才返回 DECIMAL。[`aggregate_output_type()`](../src/plan/function/aggregate.cpp) 必须随阶段变化，不能把 PARTIAL 状态类型写成最终结果类型。

新增函数前必须回答状态布局、合并规则、NULL 传播、DISTINCT/FILTER/ORDER BY 是否支持以及执行路径在哪里。只有函数名匹配而没有状态和 oracle，不应进入白名单。

## 运算符 Operator

运算符入口是 [`bind_binary_operator()`](../src/plan/operator/binary.cpp)。Trino 使用 `$operator$...` functionId，因此函数名只用于日志和分支可读性，最终边界是完整签名。

当前覆盖：

- `equal`、`less_than`、`less_than_or_equal` 的同类型比较。
- BIGINT subtract，溢出抛错而不是回绕。
- DECIMAL add、subtract、multiply、divide 和 `$divide_round_to_scale`。

DECIMAL 绑定会复算 Trino 484 的 precision、scale、integral digits 和 result scale。代码中的 `left_shift`、`right_shift`、`reduce_scale` 是执行器完成定点缩放所需的参数，不改变 Trino 声明类型。

[`scan_column_comparison()`](../src/plan/operator/binary.cpp) 只识别可直接下推 Parquet 的 BIGINT/DATE 两列比较。常量比较、复杂表达式、VARCHAR 比较和未验证类型返回 `nullopt`，由通用表达式执行器处理。

## 数据类型 Type

类型边界集中在 [`type/mapping.cpp`](../src/plan/type/mapping.cpp)，必须区分三种表示。

| 表示 | 入口 | 用途 |
|---|---|---|
| Trino 逻辑类型 | `scan_type()` | 签名、精度、scale、比较和函数语义 |
| Iceberg 物理类型 | `iceberg::ColumnProjection` | Parquet 字段、存储和分区解码 |
| Trino Page Block | `block_type()`、`numeric_block()` | Page 数组宽度、NULL 位图和字节解释 |

例如 `INTEGER` 和 `DATE` 都映射到 `INT_ARRAY`，但 `scan_type()` 保留 `integer` 与 `date` 的逻辑差异。`DECIMAL(p,s)` 在 `p <= 18` 时使用 `LONG_ARRAY`，`p > 18` 使用 `INT128_ARRAY`，执行层还要处理独立进位和溢出。

未知类型、非法 precision/scale、Page 物理变体和声明类型不一致都必须抛错。不能因为 DuckDB 能读取某个类型，就把它视为 Trino/Iceberg 合同已支持。

## 计划节点 Node

节点绑定位于 [`src/plan/node`](../src/plan/node)，共享声明在 [`binding.hpp`](../src/plan/node/binding.hpp)。

| 节点分类 | 入口 | 关键合同 |
|---|---|---|
| Scan | `bind_scan()`、`decode_scan_domain()` | Iceberg 字段 ID、split 范围、删除文件、分区值和扫描域 |
| Join | `bind_join()`、`decode_join()` | Join 类型、逻辑分布、物理 Exchange、键、residual 和输出通道 |
| Aggregation | `decode_grouped_aggregation()`、`decode_decimal_sum()` | PARTIAL/FINAL/SINGLE、分组键、状态和输出布局 |
| Window | `bind_window()` | 分区完整性、帧、排序和窗口函数 |
| Order/Limit/TopN | `decode_limit()`、`decode_top_n()`、`sort_keys()` | 排序方向、NULL 顺序、GATHER 和单缓冲约束 |
| RemoteSource/Exchange | `remote_projection()`、`bind_multi_source_exchange()` | producer fragment、REPARTITION/REPLICATE、token 和布局恒等 |
| AssignUniqueId | `decode_bigint_scan_plan()` | BIGINT ID、通道唯一和精确子树形态 |

节点绑定不是简单识别 `@type`。每个节点都要验证输入布局、输出符号、分区方案、Exchange 物理形态和父节点可见的 residual 列。Run156/Run157 的 Q21 修复就是把逻辑 `distributionType` 与物理 Local Exchange/RemoteSource 分开校验。

## 执行 lowering

绑定完成后，计划进入 [`src/task`](../src/task) 和 [`src/engine`](../src/engine)。

- 简单扫描、投影、过滤、聚合和 Join 由 C++ Task 组件执行。
- 显式开启且合同完整的路径可以 lowering 到 DuckDB pipeline。
- RemoteSource 通过 Direct Exchange client 拉取 Page，`RemotePageStream` 管理响应 body 和借用视图。
- 结果由 `ResultBuffer` 或 `BroadcastBuffer` 回收，再由 HTTP 层编码为 Trino Page response。

执行层不能重新解释未绑定 JSON。若发现计划模型缺少执行信息，应回到对应 node/expression/function/type 层补合同，而不是在执行器中按函数名猜测。

## 新增能力的最小闭环

1. 冻结真实 Trino 484 `TaskUpdateRequest`、`EXPLAIN (TYPE DISTRIBUTED)` 和 Page oracle。
2. 在对应分类层增加精确签名、布局和所有权合同。
3. 把长期字段复制进 `BigintScanPlan` 或子结构，禁止保存 JSON 指针。
4. 增加接受、拒绝、NULL、空结果、类型精度和 EOS 测试。
5. 接入聚焦 CTest/Python 合同和真实 TPC-H/Compose 差分。
6. 更新 [能力矩阵](capability-matrix.md)、[计划解析合同](plan-parsing.md) 和本地图。
7. 运行仓内注释、文档链接、新鲜度和 Python docstring Gate。

没有真实 Fragment 和结果 oracle 的能力只能标记为 `PARTIAL` 或实现中，不能写入“支持”。
