# XDuckDB 开发指南

## 评审与合入治理

仓库使用 [CODEOWNERS](.github/CODEOWNERS) 记录默认维护 owner。该文件本身只是仓内合同，只有在
GitHub 分支保护中启用 required review 和 code-owner review 后才会形成平台强制门禁。未启用保护时，
协议、执行、资源、安全、CI 或部署改动仍必须在 PR 或提交说明中记录独立维护者复核证据，不能把
公开 CI 成功、单人自测或直接推送写成 Review 已闭合。

影响 Trino 协议、Task 生命周期、Direct Exchange、资源记账、TLS/认证、对象存储凭据、部署脚本或
CI 的改动需要同时说明：

- 目标 SHA、运行环境、构建物或镜像身份；
- 已执行的本地 Gate、GitHub Actions Run 和 Artifact 摘要；
- 未执行的跨主机、长稳、等资源性能、灰度、回滚或安全审计项；
- 如果通过直接推送进入 `main`，为什么未走 PR，以及对应的事后审计与回滚方式。

## 沿调用链定位

| 要改什么 | 从哪里开始 |
|---|---|
| 查 HTTP 路由、状态码和响应头 | [HTTP 接口合同](docs/api.md) |
| 查环境变量、默认值和配置校验 | [配置参考](docs/configuration.md) |
| 先理解整体链路和所有权 | [架构与执行合同](docs/architecture.md) |
| HTTP 服务、认证与 Task 生命周期 | [server/local_worker.cpp](src/server/local_worker.cpp) 接收 Coordinator 的 Task 请求和下游取页请求。 |
| HTTP 客户端 | [server/trino_node.cpp](src/server/trino_node.cpp) 向 Coordinator 注册，[exchange/direct_exchange_client.cpp](src/exchange/direct_exchange_client.cpp) 从上游 Task 取页并在 EOS 后关闭缓冲。 |
| TaskUpdate JSON、输出缓冲描述和 Trino Page | [protocol/task_update.cpp](src/protocol/task_update.cpp)、[protocol/bigint_page.cpp](src/protocol/bigint_page.cpp) |
| Fragment 入口 | [plan/fragment.cpp](src/plan/fragment.cpp) 校验顶层输入和输出分区，选择节点绑定路径。 |
| 计划节点 | [plan/node](src/plan/node) 按扫描、Join、聚合、排序和窗口组织，校验相邻节点的列顺序、输入来源和分区要求。 |
| 表达式 | [plan/expression/parser.cpp](src/plan/expression/parser.cpp) 解析列引用、常量、`CAST`、`CASE` 和逻辑表达式。[plan/symbols.cpp](src/plan/symbols.cpp) 处理符号与列通道，[engine/expression_evaluator.cpp](src/engine/expression_evaluator.cpp) 负责执行求值。 |
| 函数 | [plan/function/scalar.cpp](src/plan/function/scalar.cpp) 校验标量函数签名。[plan/function/aggregate.cpp](src/plan/function/aggregate.cpp) 校验聚合函数签名与各阶段的输入输出类型。窗口调用在 [plan/node/window.cpp](src/plan/node/window.cpp) 随窗口帧和输入布局一起校验。 |
| 运算符 | [plan/operator/binary.cpp](src/plan/operator/binary.cpp) 绑定比较和算术的 `$operator$…` 签名，确定 DECIMAL 精度及缩放，并识别扫描可以直接处理的两列比较。 |
| 数据类型 | [plan/type/mapping.cpp](src/plan/type/mapping.cpp) 的 `scan_type()` 绑定 Iceberg 扫描列，`block_type()` 选择 Page 的物理 Block。协议层负责实际编解码。 |
| 执行与资源释放 | [task/scan_task.cpp](src/task/scan_task.cpp) 推进 Task，[engine/query_pipeline.cpp](src/engine/query_pipeline.cpp) 推进已提交的 DuckDB 查询。 |
| split、文件范围、字段与位置删除 | [iceberg/split.cpp](src/iceberg/split.cpp)、[iceberg/parquet_scan.cpp](src/iceberg/parquet_scan.cpp) |
| 输出分区、取页、确认和回收 | [exchange/bigint_partition.cpp](src/exchange/bigint_partition.cpp)、[exchange/direct_exchange_client.cpp](src/exchange/direct_exchange_client.cpp)、[exchange/result_buffer.cpp](src/exchange/result_buffer.cpp)、[exchange/broadcast_buffer.cpp](src/exchange/broadcast_buffer.cpp) |
| 逐项能力边界 | [计划能力矩阵](docs/capability-matrix.md) 按类型、表达式、运算符、函数、窗口、节点和 Exchange 列出支持、条件支持与拒绝项。 |
| 理解 TaskUpdate 到计划的解析分层 | [TaskUpdate 与计划解析合同](docs/plan-parsing.md) 按 Trino Parser 分类列出所有权、分派顺序和错误分流。 |

DuckWorker 参考 Trino 生态中 Plan、Expression、Function、Operator 和 Type 的分层方式，但不复制某个内部仓库的 Parser 目录。它把 JSON 解码、计划绑定和执行 lowering 分层保留在现有 owner 中。

| Trino 计划解析分类 | DuckWorker 对应入口 | 职责差异 |
|---|---|---|
| `PlanNode/` | [plan/node](src/plan/node) | 按 TableScan、Filter/Project、Join、Aggregation、Sort/TopN/Limit、Window、RemoteSource 绑定当前支持的节点形态。 |
| `Expression/` 与 `ExpressionParser` | [plan/expression](src/plan/expression)、[engine/expression_evaluator.cpp](src/engine/expression_evaluator.cpp) | 先把 Trino expression JSON 绑定为内部表达式模型，再由 DuckDB SQL 或本地求值路径执行。 |
| `Function/` 与 FunctionRegistry | [plan/function](src/plan/function) | 用标量和聚合签名白名单校验当前能力，不提供完整函数注册框架。 |
| `Operator/` 与 OperatorParser | [plan/operator/binary.cpp](src/plan/operator/binary.cpp) | 单独处理 `$operator$...` 的类型、精度和可下推比较条件。 |
| `Aggregation/` | [plan/node/aggregation.cpp](src/plan/node/aggregation.cpp)、[plan/function/aggregate.cpp](src/plan/function/aggregate.cpp)、[task](src/task) 聚合实现 | 区分部分聚合状态、最终合并和专用 DECIMAL/BIGINT lowering。 |
| `TypeSignature` / SourceSchema | [plan/type/mapping.cpp](src/plan/type/mapping.cpp)、[protocol/bigint_page.cpp](src/protocol/bigint_page.cpp) | 逻辑类型、Iceberg 类型和 Trino Block 物理编码必须分别校验。 |
| `OutputLayoutParser` | [protocol/task_update.cpp](src/protocol/task_update.cpp) 的 `decode_output_buffers()`、[plan/node/ordering.cpp](src/plan/node/ordering.cpp) | 校验输出缓冲类型、分区编号、封口状态和计划要求的分区布局。 |
| `PlanNodeParser` 总入口 | [plan/fragment.cpp](src/plan/fragment.cpp) 的 `decode_bigint_scan_plan()` | DuckWorker 用一个 Fragment 绑定入口按根节点分派，避免为尚未支持的形态建立空壳目录。 |

Task 首包绑定 `PlanFragment`。后续更新复用绑定结果，以 `planNodeId` 和 split sequence 去重，使用 `noMoreSplits` 封口。`SplitQueue::input_complete()` 描述队列封口及待处理项是否已取空，已取出的 split 和远端 EOS 由 Task 跟踪。[ScanTask 构造与更新](src/task/scan_task.cpp) · [SplitQueue](src/task/split_queue.cpp)

计划节点绑定行集的执行结构，例如 Join 输入和聚合阶段。表达式中的比较和算术以 Trino 484 的 `call` 形式进入标量函数绑定。入口检查内置函数身份和参数个数，再由运算符模块校验 `$operator$…` 标识与类型，由表达式解析递归绑定参数。布尔组合、`CAST`、`CASE` 和 `IN` 直接由表达式解析处理。扩展数据类型时分别检查逻辑类型、扫描表示和 Page 编码，例如 DATE 和 INTEGER 可以用同一个 Block。[逐项能力矩阵](docs/capability-matrix.md) · [兼容与验证边界](docs/compatibility.md#计划形态)

### TaskUpdate 调用链

```text
POST /v1/task/{taskId}
  新 Task：ScanTask 构造 → read_plan()
    → decode_iceberg_task_update() 提取 fragment
    → plan::decode_bigint_scan_plan() 得到 BigintScanPlan
    → ScanTask::update(first_update)
  已有执行中的 Task：ScanTask::update(request.body)
  两条路径 → SplitQueue::apply() 登记输入 → TaskScheduler::schedule()
    → 计算线程调用 ScanTask::step()
    → 等待上游页时由 Exchange 线程调用 ScanTask::fetch_remote_page()
```

`decode_bigint_scan_plan()` 是 Fragment 解析入口。输入是 Trino 484 序列化的计划及当前 Iceberg Catalog ID，返回值包括输入节点、列通道、算子参数及输出分区。函数沿用早期 BIGINT 扫描的名称，当前也绑定 DECIMAL 聚合、Join、窗口等计划。执行器根据绑定结果选择扫描、聚合或远端页流路径。收到无法绑定的计划时，HTTP 层将参数校验错误返回给 Coordinator。[Fragment 解析](src/plan/fragment.cpp) · [Task 创建与更新](src/task/scan_task.cpp)

HTTP 线程完成新 Task 的登记或已有 Task 的输入更新，然后把 Task 交给 `TaskScheduler`。调度器按当前状态选择计算线程或 Exchange 线程，推进后更新 Task 状态。结果页由下游通过独立的结果接口读取和确认。[HTTP 与调度入口](src/server/local_worker.cpp) · [结果缓冲](src/exchange/result_buffer.cpp)

| TaskUpdate 字段 | Worker 处理 |
|---|---|
| `fragment` | 创建 Task 的首包必须带 `PlanFragment` 对象。后续包可省略。若重发，`SplitQueue` 要求协议层序列化后的 Fragment 与首包保存的内容一致。执行沿用首包绑定的计划。 |
| `splitAssignments` | 每组包含 `planNodeId`、`splits` 和 `noMoreSplits`。Iceberg split 携带文件、范围和 spec。Direct Exchange split 携带上游 Task ID、HTTP(S) 地址和输出缓冲编号。 |
| `outputIds` | 解码 pipelined 缓冲类型、版本、缓冲编号及消费者封口。固定分区和任意分配要求与计划匹配的封口布局。广播可随版本登记消费者并封口。 |
| `session` | 注册模式下，为本节点首次见到的 Query 读取 `query_max_memory_per_node` 和 `resource_overcommit`，用于待交换页的内存额度。 |
| `tableCredentials`、`extraCredentials` | 校验 Iceberg 凭据对象的允许形态，`extraCredentials` 须为空。对象存储读取凭据来自部署配置。 |
| `dynamicFilterDomains`、`exchangeEncryptionKey`、`speculative` | 动态过滤集合须为空，交换密钥须省略，`speculative` 须为 `false`。 |
| `stageSpan` | 当前请求解码器未读取。 |

[原版 484 请求模型](https://github.com/trinodb/trino/blob/484/core/trino-main/src/main/java/io/trino/server/TaskUpdateRequest.java) · [XDuckDB 请求解码](src/protocol/task_update.cpp) · [任务及 Query 准入](src/server/local_worker.cpp)

### 用 TaskUpdate 定位拒绝原因

1. 根据 QueryId 定位第一个失败的 Stage 和 Task，读取 `POST /v1/task/{taskId}` 的响应正文。首个请求的 `fragment` 由 `decode_iceberg_task_update()` 提取，`outputIds` 由 `decode_output_buffers()` 校验。[HTTP 入口](src/server/local_worker.cpp) · [请求解码](src/protocol/task_update.cpp)
2. 对首包 `400`，核对 `fragment.root.@type`、`outputPartitioningScheme.outputLayout` 和 Catalog ID。`ScanTask` 构造时调用 `decode_bigint_scan_plan()`，将相邻节点、符号通道、来源和输出分区绑定成 `BigintScanPlan`。表达式先看 `@type`，对 `call` 再查 `functionId` 和 `signature`。[Fragment 绑定](src/plan/fragment.cpp)
3. 对增量 `400`，先确认重发的 `fragment` 与首包序列化结果一致，再从 `ScanTask::update()` 核对 `planNodeId`、split sequence、生产者 Fragment 和消费者分区。`SplitQueue::apply()` 在入队前校验整批。不同更新之间允许重发相同来源和 sequence 的同一 split，同批重复 sequence 或将 sequence 用于其他内容会被拒绝。`noMoreSplits` 封住该来源的新 split。RemoteSource 仍须等已登记生产者的页流到达 EOS。[Task 更新](src/task/scan_task.cpp) · [队列校验](src/task/split_queue.cpp)
4. 对能接收的计划，继续核对输出缓冲、数据 Task 落点及结果。回放产物保存在私有运行目录。[回放原版 TaskUpdate](README.md#回放原版-taskupdate)
5. 区分请求合同错误和能力缺口。JSON、字段类型、Task ID、输出缓冲和增量更新冲突由 HTTP 层同步返回 `400`。已识别的 `UnsupportedFragment` 在注册模式下必须登记为 `FAILED` Task，并通过 `TaskStatus` 返回 `REMOTE_TASK_ERROR` / `65542`；本地回放模式可继续以 `400` 暴露绑定异常。若下游 RemoteSource 读到该错误，应透传同一错误码，不要用普通 producer failure 覆盖首个根因。

单列 Iceberg 扫描的 484 回放中，同一个 Task 收到以下两个请求。两次请求的 `outputIds` 都是版本 `2`、已封口的 `PARTITIONED` 输出，缓冲 `0` 对应分区 `0`。[Trino 484 TaskUpdateRequest](https://github.com/trinodb/trino/blob/484/core/trino-main/src/main/java/io/trino/server/TaskUpdateRequest.java) · [回放程序](tests/replay_trino_scan.py)

| 请求 | `fragment` | `splitAssignments` | Worker 行为 |
|---|---|---|---|
| 首包 | `Output → TableScan` | 来源 `0`，split `sequenceId=0`，`noMoreSplits=false` | 绑定输出列和扫描来源，接收一个 split。 |
| 封口 | 省略 | 来源 `0`，`splits=[]`，`noMoreSplits=true` | 复用计划，结束该来源的派发。读完数据并关闭结果缓冲后，Task 到达 `FINISHED`。 |

### 以 TPC-H Q6 为例

用 README 的 TPC-H 对照命令加上 `--query q06 --capture-fragments`。Runner 从两套原版 Coordinator 的 QueryInfo 读取计划，保存到 `q06-fragments.json`。HTTP 首包和封口包可用上一节的回放程序核对。[本地对照命令](README.md#运行-tpc-h-iceberg-对照)

1. 扫描 Fragment 的节点结构是 `Aggregation(PARTIAL) → Project → Filter → TableScan`。`node/aggregation.cpp` 绑定阶段和输入布局，`node/scan.cpp` 将扫描列关联到 Iceberg 字段 ID。[聚合节点](src/plan/node/aggregation.cpp) · [扫描节点](src/plan/node/scan.cpp)
2. `Project` 的乘法是一个 `call`。`expression/parser.cpp` 将列引用绑定到输入通道，`function/scalar.cpp` 核对函数身份，`operator/binary.cpp` 校验 `$operator$multiply` 的签名。两个 `DECIMAL(12,2)` 产生 `DECIMAL(24,4)`。[表达式](src/plan/expression/parser.cpp) · [标量调用](src/plan/function/scalar.cpp) · [乘法签名](src/plan/operator/binary.cpp)
3. 聚合函数绑定核对 `SUM` 的参数类型、部分状态和最终类型。扫描 Task 输出承载 `VARBINARY` 状态的 Trino Page，最终 Fragment 的 `RemoteSource` 从上游取页，`Aggregation(FINAL)` 合并状态并输出 `DECIMAL(38,4)`。[聚合函数](src/plan/function/aggregate.cpp) · [逻辑类型与 Block 映射](src/plan/type/mapping.cpp) · [Task 执行](src/task/scan_task.cpp)

## 扩展算子、函数和类型

1. 用原版 Trino 484 在目标 Catalog 生成真实 `EXPLAIN (TYPE DISTRIBUTED)`，定位相关 `PlanFragment` 和生产者输入。保留参数类型、NULL、分区布局、聚合阶段与中间状态。
2. 在计划层校验签名和输入输出布局。将逻辑类型、执行表示和 Trino Block 编码分别核对。`INTEGER` 与 `DATE` 共享物理 Block，逻辑类型决定比较与转换。DECIMAL 需要同时核对精度、刻度和溢出。
3. 在执行层处理等待、取消、上游失败和输出背压。注释说明谁持有连接、数据页或字符串视图，锁在哪一层，以及何时允许释放、重试或推进 token。
4. 使用同一个计划形态覆盖接受和拒绝路径。比较结果类型、NULL、重复行、顺序及数据 Stage 落点。有 pipeline 开关的路径回读对应 Task 标记，并验证关掉开关后的执行。

## 注释与函数合同

注释说明不能从函数名直接看出的合同，不逐行复述代码。公开头文件优先说明输入所有权、字符串或 Page 视图生命周期、失败异常、线程和锁边界。`.cpp` 实现优先说明协议口径、数值精度、资源记账、状态转换和回滚条件。

新增或修改函数时至少回答以下问题：

- 输入 JSON、`string_view`、Page 或 DuckDB chunk 归谁所有，调用返回后是否仍有效。
- 非法输入、溢出、OOM、spill、上游失败和取消分别抛出或返回什么。
- 函数是否加锁，是否在持锁期间执行 HTTP、DuckDB 或磁盘 I/O。
- 谁负责释放 C API 句柄、临时表、Appender、Page 和远端响应。
- 注释中的阈值、默认值和错误码必须与当前实现一致，不能只写设计意图。

纯 getter、简单遍历和类型映射保持短注释或不注释。复杂算法、协议编解码、并发状态和资源生命周期必须有函数级合同。修改注释后运行合同关键词审计和注释剥离等价审计，确认关键合同没有丢失，也没有顺带改变代码 token。

```sh
python3 -m unittest tests.contract_comment_audit_test tests.comment_token_audit_test
python3 -m unittest tests.header_contract_audit_test
python3 -m unittest tests.configuration_contract_audit_test
python3 -m unittest tests.workflow_command_audit_test
python3 -m unittest tests.docs_contract_audit_test
python3 -m unittest tests.doc_freshness_audit_test
python3 tests/contract_comment_audit.py
python3 tests/header_contract_audit.py
python3 tests/configuration_contract_audit.py
python3 tests/comment_token_audit.py src src
python3 tests/workflow_command_audit.py
python3 tests/docs_contract_audit.py
python3 tests/doc_freshness_audit.py
```

企业级注释分级、禁止项和审计口径见 [函数注释与合同审计](docs/comment-contracts.md)。

## 回归矩阵

| 变更 | 最小核对 |
|---|---|
| Plan、split、表达式、分区与 Block | `iceberg_split`。触及 Trino Page 时加 Java oracle，触及 TaskUpdate 时加真实首包和增量回放。 |
| HTTP、调度、缓存、取消或停机 | `local_worker_http`。触及 Direct Exchange 失败水位、token gap 或上游错误透传时运行 `remote_source_token_gap`。触及跨节点交互时加双 Worker HTTPS，并核对节点掉线后新查询是否恢复。触及停机与升级流程时，用 [本机排空演练](docs/operations.md#在本机复现排空) 检查摘除前后的 Task 实例、剩余节点路由和进程回收。 |
| SQL 或执行语义 | 原版 Trino Java Worker 差分，先跑聚焦 SQL，再跑覆盖相关 Fragment 的 TPC-H。 |
| Runner 与对账 | `tests/tpch_result_comparison.py`，再执行一轮 Runner 并核对实际输入、结果和路由。 |
| 构建、依赖或镜像 | 受限并发 Release 构建、CTest、Java Page 字节对照、双 Worker Compose，保留二进制及镜像身份。 |

构建与复现命令见 [README](README.md#从源码构建和验证) 和 [CI 工作流](.github/workflows/build.yml)。最小本地入口如下。

```sh
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
CMAKE_BUILD_PARALLEL_LEVEL=2 cmake --build build/release --parallel 2
ctest --test-dir build/release --output-on-failure --parallel 1
python3 tests/tpch_result_comparison.py
```

差分优先用脚本自产数据并冻结 Iceberg 快照。把临时 Catalog、证书、日志和二进制放在 `test/localrun/`。分享问题时提交可脱敏的输入摘要、完整命令、退出码、QueryId 与首个失败 Task，以及源码和制品校验和。修改之前的失败证据与修改之后的通过证据各自保留。
