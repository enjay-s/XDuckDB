# TaskUpdate 与计划解析合同

本文回答 DuckWorker 如何解析 Trino 484 的 `TaskUpdateRequest`、`PlanFragment`、表达式、函数、运算符和类型。代码中没有一个名为 `PlanParser` 的总类，因为协议解码、计划绑定和执行 lowering 是三个不同合同。把它们混在同一个 Parser 中会让 JSON 生命周期、Trino 语义和 DuckDB 执行选择互相耦合。

能力清单以 [计划能力矩阵](capability-matrix.md) 为准，HTTP 状态和响应头以 [HTTP 接口合同](api.md) 为准，线程和资源所有权以 [架构与执行合同](architecture.md) 为准。
按表达式、函数、运算符、类型、节点和执行 lowering 查找代码 owner 时，先读 [计划分类与扩展地图](plan-categories.md)。

## 分层结论

| 层 | 入口 | 输入 | 输出 | 失败类型 |
|---|---|---|---|---|
| HTTP 接入 | [`local_worker.cpp`](../src/server/local_worker.cpp) 的 `serve_local()` | HTTP body、路径、认证头 | 原始请求上下文和 Task 响应 | `400`、`401`、`404`、`503` |
| 协议解码 | [`task_update.cpp`](../src/protocol/task_update.cpp) 的 `decode_iceberg_task_update()` | `TaskUpdateRequest` JSON | 自有 `TaskUpdate`，复制 Fragment 和 split 字段 | `std::invalid_argument` |
| 输出缓冲解码 | 同文件 `decode_output_buffers()` | `outputIds` JSON | `OutputBuffers` | `std::invalid_argument` |
| Fragment 绑定 | [`fragment.cpp`](../src/plan/fragment.cpp) 的 `decode_bigint_scan_plan()` | 已复制的 Fragment JSON | `BigintScanPlan` | `invalid_argument` 或 `UnsupportedFragment` |
| 分类绑定 | `src/plan/node`、`expression`、`function`、`operator`、`type` | `yyjson_val*` 和符号布局 | 内部表达式、节点计划和 Block 类型 | 同上 |
| 执行 lowering | [`scan_task.cpp`](../src/task/scan_task.cpp)、`src/task`、`src/engine` | `BigintScanPlan` 和运行时 split | DuckDB pipeline、专用算子和 Trino Page | 资源、协议或执行异常 |

`decode_iceberg_task_update()` 返回的 `TaskUpdate` 拥有 `fragment` 字符串和 split 中的路径、主机、凭据形态字段。它不保留 HTTP body 或 yyjson 文档指针。`decode_bigint_scan_plan()` 在单次调用内读取 JSON 并生成 `BigintScanPlan`，该计划复制需要长期保存的符号、常量、精度、分区和字符串，不保存 `yyjson_val*`。

![TaskUpdate 解析与执行分层](assets/taskupdate-parsing-flow.svg)

## 完整解析链

```text
POST /v1/task/{taskId}
  -> local_worker.cpp 读取并限制请求体
  -> 校验 JWT、Task ID 和请求模式
  -> decode_iceberg_task_update(body)
       -> 校验 tableCredentials / extraCredentials
       -> 校验 dynamicFilterDomains、exchangeEncryptionKey、speculative
       -> 复制 fragment 为独立字符串
       -> splitAssignments
            -> Iceberg split: read_split()
            -> Remote split: read_remote_split()
  -> decode_output_buffers(outputIds)
  -> 新 Task: ScanTask 构造
       -> read_plan()
       -> decode_bigint_scan_plan(fragment, catalogId)
            -> 读取 outputPartitioningScheme 和 outputLayout
            -> 分派 root:
                 Output -> Limit / TopN / Project / Join / Aggregation / Window / RemoteSource / TableScan
                 -> expression/parser.cpp
                 -> function/scalar.cpp 或 function/aggregate.cpp
                 -> operator/binary.cpp
                 -> type/mapping.cpp
       -> ScanTask::update(firstUpdate)
  -> SplitQueue::apply()
  -> TaskScheduler
  -> ScanTask::step() 或 fetch_remote_page()
```

后续 `POST /v1/task/{taskId}` 通常没有 `fragment`。HTTP 层复用已登记的 `ScanTask` 和首包绑定结果，只把新的 split、`noMoreSplits` 或输出缓冲版本交给 `ScanTask::update()`。如果后续请求重发 Fragment，协议层要求其序列化内容与首包一致。

## 为什么没有 PlanParser

DuckWorker 参考 Trino 计划解析中常见的 PlanNode、Expression、Function、Operator、TypeSignature 和 OutputLayout 边界，保留分类职责，但没有复制一套空壳目录或通用注册框架。

| Trino 计划解析分类 | DuckWorker 合同入口 | 不做什么 |
|---|---|---|
| `PlanNode/` | [`src/plan/node`](../src/plan/node) | 不为所有 Trino 节点建立空实现，只绑定当前执行器能证明语义的节点形态。 |
| `Expression/` | [`expression/parser.cpp`](../src/plan/expression/parser.cpp) 和 [`engine/expression_evaluator.cpp`](../src/engine/expression_evaluator.cpp) | 不把任意 Trino AST 直接交给 DuckDB SQL，先绑定类型和输入通道。 |
| `Function/` | [`function/scalar.cpp`](../src/plan/function/scalar.cpp)、[`function/aggregate.cpp`](../src/plan/function/aggregate.cpp) | 不做完整函数注册表，只登记有精确签名和执行实现的白名单。 |
| `Operator/` | [`operator/binary.cpp`](../src/plan/operator/binary.cpp) | 不依赖函数名猜测语义，逐项校验 `$operator$...`、类型和 DECIMAL 精度。 |
| `Aggregation/` | [`node/aggregation.cpp`](../src/plan/node/aggregation.cpp)、聚合函数和 `src/task` | 不把 PARTIAL 状态、FINAL 合并和输出类型混为一层。 |
| `TypeSignature` / SourceSchema | [`type/mapping.cpp`](../src/plan/type/mapping.cpp)、[`protocol/bigint_page.cpp`](../src/protocol/bigint_page.cpp) | 不把 DuckDB 类型当作 Trino 逻辑类型，也不把物理 Block 当作逻辑类型。 |
| `OutputLayoutParser` | `decode_output_buffers()`、[`node/ordering.cpp`](../src/plan/node/ordering.cpp) | 不接受与计划分区不匹配的缓冲布局。 |
| `PlanNodeParser` 总入口 | `decode_bigint_scan_plan()` | 名称保留 `BigintScan` 历史，实际是所有受支持 Fragment 的统一绑定入口。 |

这个结构使新增能力可以沿“真实计划样本 -> 签名绑定 -> 执行合同 -> Page 对照”扩展，而不是只增加一个按名称分发的 Parser。

关键入口由 [`tests/docs_contract_audit.py`](../tests/docs_contract_audit.py) 的计划符号合同固定。
合同同时检查源码定义片段和本文或 [计划分类与扩展地图](plan-categories.md) 中的引用，避免函数改名后文档仍指向旧入口。
该 Gate 是有限文本合同，不替代 C++ 编译、真实 Fragment 回放或 Trino 差分。

## 函数级入口索引

下表把分类目录映射到当前代码中的真实入口。新增能力时应先改对应层，再让执行层消费长期计划模型。

| 分类 | 真实入口 | 输入和所有权 | 输出或职责 |
|---|---|---|---|
| HTTP 接收 | `server::serve_local()` | HTTP body、路径、认证头和 Task 注册表 | 路由、JWT、Task 准入、状态和结果响应。 |
| TaskUpdate 解码 | `protocol::decode_iceberg_task_update()` | `string_view` JSON，只在调用内有效 | 自有 `TaskUpdate`，复制 Fragment、split 和凭据形态字段。 |
| Task 读计划 | `task::read_plan()` | 首包 `string_view` 和 Catalog 配置 | 先解 TaskUpdate，再把已复制 Fragment 交给 Fragment 绑定。 |
| Split 准入 | `task::SplitQueue::apply()`、`try_pop()` | 已解码的 `TaskUpdate` 和 Fragment 来源集合 | 整批校验、sequence 去重、封口检查和待执行队列；已弹出项由 Task 跟踪。 |
| Fragment 总绑定 | `plan::decode_bigint_scan_plan()` | 已复制的 Fragment 字符串 | `BigintScanPlan`，统一分派节点、布局和分区合同。 |
| 输出布局和排序 | `detail::output_buckets()`、`hash_channels()`、`sort_keys()`、`remote_projection()` | Fragment JSON 视图和输出符号布局 | 输出桶、HASH 通道、SortKey 和 RemoteSource 投影。 |
| Limit / TopN | `detail::decode_limit()`、`decode_top_n()` | Limit/TopN JSON、输出布局和符号名 | 行数、排序键、分区要求和最终通道映射。 |
| Scan | `detail::bind_scan()`、`decode_scan_domain()`、`read_only_iceberg_handle()` | TableScan JSON、字段布局和 Catalog 授权 | Iceberg 字段、split 投影、扫描域和只读 Catalog 身份。 |
| Aggregation | `detail::decode_grouped_aggregation()`、`decode_decimal_sum()`、`bind_bigint_aggregation()`、`aggregate_outputs()` | Aggregation JSON、输入输出布局 | PARTIAL/FINAL 聚合计划、状态类型和输出通道。 |
| Join | `detail::bind_join()`、`join_outputs()`、`join_exchange_layout()`、`bind_null_aware_anti_join()` | Join JSON、左右布局和剩余谓词 | Join 键、侧别、广播约束、输出通道和 residual。 |
| Window | `detail::bind_window()` | Window JSON、分区和排序布局 | 窗口函数、帧、分区完整性和输出投影。 |
| Expression | `detail::decode_expression()`、`bind_projection()`、`expression_type()` | `yyjson_val*`、声明类型、输入通道和 Project scope | 复制常量后的 `ScalarExpression` 和输出投影；JSON 视图不逃逸。 |
| Scalar function | `detail::decode_scalar_call()`、`like_filter()` | call JSON、Trino 签名和参数布局 | 标量表达式或可下推 LIKE 约束。 |
| Aggregate function | `detail::aggregate_call()`、`aggregate_output_type()` | AggregationFunction JSON 和 partial 标志 | `AggregateCall` 中间态、输入/结果类型和状态布局。 |
| Operator | `detail::bind_binary_operator()`、`scan_column_comparison()` | `$operator$...` ID、左右类型和 DECIMAL 精度 | 二元表达式或可下推的列间比较。 |
| Type mapping | `detail::scan_type()`、`block_type()`、`numeric_block()` | Trino/Iceberg 类型名和 Block 数据 | 扫描类型、物理 Block 类型和拥有数据的数值列。 |
| Page 编码 | `protocol::encode_projection()`、`decode_projection()`、`encode_bigint_pages()` | 长期列模型或 Page body | Trino Page/Block 字节和 framing。 |
| 执行 lowering | `ScanTask::step()`、`ScanTask::step_join_pipeline()`、`QueryPipeline::step()` | `BigintScanPlan`、split 和运行时连接 | DuckDB pipeline、专用算子、结果页和 Task 状态。 |

## Fragment 顶层分派

`decode_bigint_scan_plan()` 先读取 `outputPartitioningScheme`、`outputLayout`、`partitioning.handle.function` 和 `bucketToPartition`，然后才看根节点。这样节点绑定器一开始就能知道输出是 `SINGLE`、`HASH`、`ROUND_ROBIN` 还是 `BROADCAST`。

根节点按当前实现顺序识别：

1. `Output`：校验输出符号与分区布局一致后进入 `source`。
2. `Limit`：要求单缓冲 `SINGLE`，交给 `decode_limit()`。
3. `AssignUniqueId`：绑定 BIGINT 唯一列，再检查源节点是否为受支持 Join。
4. `TopN`：要求单缓冲，交给 `decode_top_n()`。
5. `RemoteProjection` / Exchange：绑定 RemoteSource、排序和投影。
6. `Window`：交给 `bind_window()`，校验窗口函数、帧、分区和排序。
7. `Aggregation`：优先尝试分组聚合，再尝试 DECIMAL SUM 状态和普通 BIGINT 聚合。
8. `Project` / `Filter` / `Join`：剥离不改变语义的投影和过滤，再绑定 Join。
9. `TableScan` 或带扫描域的过滤节点：交给 `bind_scan()`。

分派顺序不是公开 API 合同。扩展时必须用真实 Fragment 确认节点嵌套，不能只依据 `@type` 名称判断。

## Run156 Q21 的 Left UniqueId 形态

Run156 的 Q21 Fragment 2 不是“右表去重后做 RIGHT JOIN”的旧假设，而是下面这条真实合同链：

```text
Outer PARTIAL count(*)
  -> Project/Filter
  -> SINGLE bool_or(subquerytrue_55)
       -> LEFT JOIN residual: NOT(suppkey_38 = suppkey_0)
            -> left: AssignUniqueId(unique)
                 -> Project references/constants
                 -> FINAL 九键归并聚合
                      -> RemoteSource(REPARTITION, fragment 3)
            -> right: LOCAL GATHER
                 -> RemoteSource(REPLICATE, fragment 8)
```

这里必须区分逻辑分布和物理交换。Join 节点的 `distributionType=REPLICATED` 表示 Trino 逻辑计划选择复制侧，但该具体代价形态没有把左侧 UniqueId 子树改成广播；左侧 FINAL 聚合的 RemoteSource 仍是 `REPARTITION`，右侧则通过 `GATHER + REPLICATE` 把三列物理布局送到当前 Task。绑定器因此使用 `partitioned_replicated=true` 接受“逻辑 REPLICATED + 物理左侧分区探测 + 右侧 REPLICATE”的组合，而不是把整个 Join 简单标成右广播或把右侧强制改成 `REPARTITION`。

`preGroupedSymbols` 可以包含全部十个 SINGLE 分组键的排列，只要键集合与 `groupingKeys` 完全相同。`AssignUniqueId` 产生的 `unique` 也参与该 SINGLE 聚合；执行仍按本次复制出的键通道聚合，不依赖 JSON 数组顺序。若 `preGroupedSymbols` 只包含部分键、包含未知符号或出现 `groupIdSymbol`，绑定继续拒绝。

Join residual 的输入布局不能只使用 Join 的 `leftOutputSymbols + rightOutputSymbols`。Run156 的 `rightOutputSymbols` 只声明 `subquerytrue_55`，但 `filter` 还读取物理右侧列 `orderkey_36` 和 `suppkey_38`。绑定器使用右侧 Exchange/RemoteSource 的完整物理布局解析 residual，再把 `suppkey_38` 映射到正确通道。`suppkey_38` 不需要出现在最终 Join 输出中，但必须存在于 residual 可访问的物理输入布局中。

SINGLE `bool_or` 是 Join 原始行上的单阶段聚合，不是 PARTIAL/INTERMEDIATE 状态。解码到外层 PARTIAL `count(*)` 时，内层 SINGLE 计划会移动到 `finalize_local_aggregation`，外层 `grouped_aggregation` 仍负责最终计数和 `NOT coalesce(bool_or, false)` 过滤。执行顺序固定为 C++ Join 输出 -> SINGLE `bool_or` -> 外层 PARTIAL count。该复杂链当前不会强行 lowering 到 DuckDB Join pipeline；`JoinPipelinePlan::bind()` 必须拒绝后回退已有 C++ Join，避免把未经完整 Page 对账的投影链放进快速路径。

`bucketToPartition=[0,1]` 是让 Fragment 通过输出分区合同的调度映射代表值，不是从 Run156 原始 TaskUpdate 请求体逐字节读回的结论。本地捕获的原始 PlanFragment 可能不包含该字段，因为 Trino 调度器会在 `SqlStage` / `PipelinedQueryScheduler` 阶段补充节点到 partition 的映射。回归夹具固定 `[0,1]` 后，还会删除该字段并断言 HASH 输出必须继续拒绝，防止映射缺失时误绑定。

该形态的机器回归入口是 [q21_fragment_contract_test.cpp](../tests/q21_fragment_contract_test.cpp) 与夹具 `q21_run156_fragment2.json`、`q21_run156_fragment3.json`。前者绑定真实 Fragment 的节点身份、宽度、聚合阶段和 bucket mapping 必需性；后者覆盖 `TRUE/FALSE/NULL`、未匹配 LEFT JOIN 行、residual、`bool_or` 和外层 `count(*)` 语义。

## Run157/Run158 Q21 的 Right Partitioned 形态

Run157 失败后确认，Run156 的特例不能只依据“存在已验证物理布局”放行 Join，还必须显式锁定 Join 节点的逻辑 `distributionType`。Run157 的真实 Fragment 2 是：

```text
RIGHT JOIN 334 distributionType=PARTITIONED
  left  = RemoteSource 1334, fragment 3, REPARTITION
  right = LOCAL REPARTITION/HASH(orderkey_16) 1608
          -> AssignUniqueId 333
          -> Project 346
          -> FINAL aggregation 301
          -> LOCAL REPARTITION 1748
          -> RemoteSource 1754, fragment 4
```

`decode_join()` 因此把布尔放行改成 `verified_distribution` 合同：Run156 分支只接受 `REPLICATED`，Run157/Run158 分支只接受 `PARTITIONED`。PARTITIONED 分支还必须确认本地 Exchange 是 `LOCAL REPARTITION/HASH`，HASH 通道等于 Join 键，`inputs` 与 `outputLayout` 逐通道恒等，`AssignUniqueId` 符号为 BIGINT，并且右侧链是 `Exchange -> AssignUniqueId -> Project -> FINAL`。

该形态的聚合阶段与 Run156 不同。Run157/Run158 断言 `1728 PARTIAL count(*)`、`1737 PARTIAL bool_or(subquerytrue_55)` 和 `291 FINAL bool_or(bool_or)`，不能把它误写成 Join 原始行上的单层 SINGLE `bool_or`。机器回归入口是 [q21_fragment_contract_test.cpp](../tests/q21_fragment_contract_test.cpp) 与夹具 `q21_run157_right_partitioned_fragment2.json`。

夹具中的 `bucketToPartition=[0,1]` 仍是调度映射代表值，不是 Run157 原始 TaskUpdate 逐字节字段。Run158 已用真实 GitHub CI 的 Tiny 与 SF1 Q21 结果验证该合同，但原始请求体逐字节回放仍应作为独立证据边界保留。

## 表达式解析合同

表达式入口是 `decode_expression(node, declared_type, inputs, depth, scope)`。

- `node` 是当前 Fragment JSON 中的 yyjson 值，只在解码调用内有效。
- `declared_type` 是父节点要求的 Trino 类型，返回类型必须与它一致。
- `inputs` 是当前输入布局，符号名通过 `numeric_channel()` 映射为执行通道。
- `depth` 限制递归深度，当前上限为 12。
- `scope` 表示连续 Project 的 assignment 链，用于把上游符号展开到真实表达式。

已绑定的表达式形态包括列引用、常量、CAST、AND/OR/NOT、IS NULL、IN、SEARCHED CASE、COALESCE、LIKE、SUBSTRING、YEAR、LEAST/GREATEST，以及白名单标量 call。常量会复制到 `ScalarExpression`，列引用绑定为通道编号；类型名称和部分 JSON 派生字符串仍由 Fragment 文档或已复制计划中的类型信息保证。

`expression_type()` 用于读取 call、case、coalesce 和逻辑节点的静态返回类型。它返回 `string_view`，只允许在 `decode_bigint_scan_plan()` 的当前绑定调用内使用；`BigintScanPlan` 和 `ScalarExpression` 不保存该视图，长期类型信息必须转换为枚举、精度或 `std::string`。

## 函数和运算符合同

### 标量函数

`decode_scalar_call()` 同时检查 Trino function ID、签名返回类型、参数数量和参数类型。DuckDB 中存在同名函数不构成兼容理由。例如 `year(date)` 必须绑定 `year(date):bigint`，`substring` 必须保留 Trino 的起始位置和长度语义。

### 聚合函数

`function/aggregate.cpp` 区分普通聚合签名和 PARTIAL 状态。`count`、`sum(bigint)`、`sum(decimal)`、`avg(decimal)`、`bool_or`、`min/max` 等只能按已验证签名进入专用状态或 DuckDB 聚合路径。`DISTINCT`、`FILTER`、`ORDER BY` 和未知聚合不按名称猜测。

### 运算符

`operator/binary.cpp` 处理 Trino 的 `$operator$...` ID。比较运算符负责同类型和可排序性，算术运算符负责 DECIMAL precision/scale、溢出和舍入。扫描下推只接受实现层能直接转换的比较形态，不能把所有表达式都下推到 Parquet 扫描。

## 类型的三种表示

扩展类型时必须分别处理：

| 表示 | 位置 | 要回答的问题 |
|---|---|---|
| Trino 逻辑类型 | Fragment `type`、function signature | 精度、刻度、NULL、比较和函数签名是什么。 |
| Iceberg 物理类型 | `iceberg/projection.hpp`、`type/mapping.cpp` | Parquet 如何存储，字段 ID 和分区值如何解码。 |
| Trino Page Block | `protocol/bigint_page.cpp`、`block_type()` | Page 使用什么数组编码，字节序、宽度和 NULL 位图如何处理。 |

例如 `DATE` 和 `INTEGER` 可以共享 `INT_ARRAY`，但逻辑比较、函数和日期语义不同。DECIMAL `p <= 18` 使用 `LONG_ARRAY`，`p > 18` 使用 `INT128_ARRAY`，执行层还要处理独立进位和溢出。只让 C++ 编译通过不能证明类型正确。

## Page 编解码所有权

Trino 数据从计划绑定进入执行后，还要经过 Block、Page 和 HTTP 多页 framing 三层编码。三者不能合并成一个“JSON/Page Parser”。

| 层 | 当前入口 | 输入和输出 | 生命周期合同 |
|---|---|---|---|
| Block | `append_column()`、`read_fixed()`、`read_variable()`、`read_projection_column()` | C++ optional 列与 Trino Block 字节 | 编码结果追加到调用方的 `std::string`。解码固定宽度列和数值列时拥有值。 |
| Page | `encode_projection()`、`decode_projection()`、`PageProjection::decode()` | 多列 `ProjectionColumn` 与单个 Page 字节 | Page 头记录 positions、raw size、serialized size 和 channel 数。VARCHAR 解码出的 `string_view` 借用 Page body，调用方必须在 body 存活期内消费或复制。 |
| HTTP framing | `frame_serialized_pages()`、`split_serialized_pages()`、`encode_bigint_pages()`、`decode_bigint_pages()` | 一个或多个完整 Page 与响应 body | framing 写入 magic、XXH64 checksum、页数和连续 Page 载荷。切分函数只返回指向 body 的 Page 视图，不复制 Page。 |

`PageProjection` 先按 Fragment 声明的 `BlockType` 校验物理变体，再按 `output_channels` 重排。同一源列输出到多个通道时，非最后一次引用复制，最后一次引用可以移动。这样重复输出不会让两个通道共享同一可变列所有权。

Remote Source 的所有权更严格。`exchange::fetch_remote()` 返回的 `RemotePage.body` 拥有 HTTP 响应内存，`RemotePageStream::State` 保存该 body 和 `split_serialized_pages()` 产生的视图。DuckDB 表函数读取 VARCHAR 时，字符串视图必须在同一 State 或当前 chunk 生命周期内有效。DuckDB 执行线程取数和 Exchange 线程替换 body 通过同一把状态锁协调，不能在锁外让旧视图继续被 DuckDB 访问。

JSON Domain 和常量中的 Block 使用 base64。`decode_scalar_block()` 先解码并规范化 base64，再按单值或两位置 RLE 边界解析。返回的 `Scalar` 拥有字符串副本，因此计划对象可以长期保存；这与 Direct Exchange Page 中借用 body 的 VARCHAR 视图不同。

解码侧还会校验 Page positions 上限、channel 上限、声明长度、checksum、Block 名称、空值位图数量、offset 单调性、字典 ID 边界和尾随字节。任何一项不匹配都抛出协议错误，不能用零值或截断页继续执行。

## 错误分流

| 异常 | 典型触发点 | 注册模式行为 | 本地回放行为 |
|---|---|---|---|
| `std::invalid_argument` | JSON 损坏、字段类型错误、Task ID/planNode 不匹配、缓冲编号非法、split 边界错误 | 首包同步 `400`，或在 Task 状态中记录合同错误 | 同步 `400` |
| `plan::UnsupportedFragment` | Fragment 可识别，但节点、函数、运算符、类型或帧语义未实现 | 创建终态 `FAILED` Task，返回 `200 TaskInfo`，错误为 `REMOTE_TASK_ERROR` / `65542` 和 `XDuckDBUnsupportedFragment` | 抛出并由回放 HTTP 层返回 `400` |
| `std::runtime_error` / 资源异常 | JSON 序列化失败、DuckDB/OOM、spill、远端失败 | 映射为 Task 失败和对应 Trino 错误码 | 由测试报告记录 |

这个分流很重要。畸形请求是调用方合同错误，应返回 `400`；计划形态未实现是 Worker 能力缺口，Trino Coordinator 需要通过 TaskStatus 看到稳定终态，而不是把首包 HTTP 错误当成可随意重试的传输失败。

## split 和输出缓冲

Iceberg split 在 `read_split()` 中校验 Catalog handle、`planNodeId`、Parquet 格式、加密字段、文件范围、spec ID、分区 Block 和 position delete 预算。`bind_partition_values()` 再用 Fragment 中的 partition spec 把 Block 绑定到 Iceberg field ID，并检查 partition domain 约束。

Remote split 在 `read_remote_split()` 中校验 `RemoteSplit`、`direct` exchange、producer Task ID、IPv4 host、端口、结果路径和 buffer 编号。协议解码只验证形状，真正连接前还要经过 `TrinoNode` 的 peer/TLS 白名单。

`decode_output_buffers()` 要求 pipelined 输出有类型、版本、封口标记和连续消费者编号。非广播输出必须是从 0 开始的连续编号；广播允许按消费者登记独立 token。计划要求的 HASH key 数量、bucket mapping 和分区函数还会在 Fragment 入口二次校验。

## 调试一个解析失败

1. 保留对应 QueryId、Stage、Task ID 和首个失败 Task，不保存完整凭据或大响应到公开文档。
2. 用原版 Trino 484 的 `EXPLAIN (TYPE DISTRIBUTED)` 和真实 `TaskUpdateRequest` 复现，确认 Fragment 来自当前版本。
3. 看 HTTP 响应或 TaskStatus 的错误类型。`400` 优先查 JSON 字段和合同；`XDuckDBUnsupportedFragment` 查能力矩阵。
4. 从根 `@type` 沿 `source`、`sources`、`assignments` 定位节点，再看表达式 `@type` 和 function signature。
5. 对 DECIMAL、DATE、INTEGER 和 VARBINARY 同时核对逻辑类型、Iceberg 类型和 Page Block。
6. 用 `tests/replay_trino_scan.py` 或聚焦 CTest 固定请求，再运行 Python 差分和双 Worker E2E。

## 新增计划形态的验收顺序

1. 取得真实 Trino 484 Fragment 和 split，不手工猜测 JSON。
2. 在对应 `plan/node`、`expression`、`function`、`operator` 或 `type` 中增加精确绑定。
3. 在执行层明确字符串视图、常量副本、连接、Page 和 buffer 的所有权。
4. 同时添加接受和拒绝用例，覆盖 NULL、空结果、重复行、类型精度、分区路由、EOS 和错误码。
5. 运行聚焦 CTest、`tests/tpch_result_comparison.py` 和相关 TPC-H/双 Worker 场景。
6. 更新 [能力矩阵](capability-matrix.md)，把“条件支持”的限制写全。

没有真实 Fragment、Page oracle 或端到端差分的分支，只能标为实现中或 `PARTIAL`，不能写成已兼容。
