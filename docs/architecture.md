# DuckWorker 架构与执行合同

DuckWorker 是嵌入 DuckDB 的独立 C++ Trino Worker。它不替代 Trino Coordinator，也不重新实现 SQL 解析、Catalog、优化器或 Stage 调度。Coordinator 负责这些控制面职责，DuckWorker 只接收已经规划好的 `PlanFragment`、split 和输出缓冲合同，执行分配给本节点的行集并返回 Trino Page。

本文描述当前源码的运行时结构。版本和已验收范围以 [兼容性矩阵](compatibility.md) 为准，构建和复现命令以 [README](../README.md) 为准。
具体路由、状态码、认证头和分页头见 [HTTP 接口合同](api.md)，全部文档入口见 [文档索引](README.md)。
公开函数和复杂实现的注释合同、所有权问题与 token 等价审计见 [企业级函数注释与合同审计](comment-contracts.md)。

## 进程边界

```text
Trino Coordinator
  - SQL 解析、访问控制、Iceberg 快照、优化和 Stage 切分
  - 通过 /v1/announce 发现 DuckWorker
  - 通过 POST /v1/task/{taskId} 下发 TaskUpdateRequest
          │
          ▼
DuckWorker 进程
  ┌──────────────────────────────────────────────────────┐
  │ HTTP 层：认证、Task 登记、状态、结果、ACK、取消      │
  │ Task 注册表与准入控制                                 │
  │ Scheduler：计算线程和远端取页线程                     │
  │ ScanTask / Join / Aggregation / Order / Window        │
  │ DuckDB 实例、连接、pipeline、临时表和溢写            │
  │ Exchange Buffer：ResultBuffer / BroadcastBuffer      │
  └───────────────┬──────────────────────┬───────────────┘
                  │ Iceberg/Parquet      │ Direct Exchange
                  ▼                      ▼
          本地文件或 S3 兼容存储     其他 DuckWorker/Trino Worker
```

Worker 对 Coordinator 暴露 Trino 484 兼容的节点和 Task 路径。Worker 之间直接交换未压缩的 Trino Page；HTTP 模式没有传输加密，HTTPS 模式由 TLS 保护连接。SQL 客户端始终连接 Coordinator，不直接连接 DuckWorker。

![DuckWorker 运行时架构与数据合同](assets/duckworker-runtime-architecture.svg)

## HTTP server 与 HTTP client 入口

DuckWorker 同时包含入站 HTTP server 和出站 HTTP client，但二者职责不同。

| 类型 | 代码入口 | 职责 |
|---|---|---|
| 入站 HTTP server | [local_worker.cpp](../src/server/local_worker.cpp) 的 `serve_local()` | 监听 HTTP/HTTPS，注册 `/v1/info`、`/v1/memory`、Task、结果、ACK、DELETE、metrics 和 exchange-timing 路由，执行认证、Task 准入和状态读写。 |
| 节点注册与控制面 client | [trino_node.cpp](../src/server/trino_node.cpp) 的 `TrinoNode::announce()` | 向 Coordinator 的 `/v1/announce` 注册 Worker，生成 JWT，并保存 Coordinator、TLS 和 Exchange peer 配置。 |
| Direct Exchange client | [direct_exchange_client.cpp](../src/exchange/direct_exchange_client.cpp) 的 `exchange::fetch_remote()` | 按 RemoteSplit 和 token 从其他 Worker 或 Trino Worker 拉取结果页，处理重试、响应校验和 EOS 后关闭缓冲。 |
| 进程启动与配置 | [main.cpp](../src/server/main.cpp) | 解析端口、Catalog、仓库、资源预算、TLS、开关和环境变量，构造 DuckDB 与 `TrinoNode` 后调用 `serve_local()`。 |

回环回放模式把 Task 路由固定为 `/v1/task/local`，不启用注册模式的内部 JWT 流程。注册模式使用 `/v1/task/{taskId}`，并由 `TrinoNode` 校验入站 JWT、TLS 和 Exchange 主机白名单。

## 设计改动落点与 Trino 边界

### 企业级收口状态

当前代码已经把“协议兼容”和“生产替换”分成两个验收层级。`main` 的公开文档、核心头文件合同和聚焦本地 Gate 已覆盖 HTTP 生命周期、TaskUpdate 分层、Page 所有权、Direct Exchange 重试、输出缓冲回收、资源错误映射和停机排空。阅读时应以 `git rev-parse HEAD`、远端 `main` 读回和该精确 SHA 的 GitHub Actions 终态为准；本文不复制会随提交快速变化的 Run 编号。精确 SHA 的 CI 终态、跨物理主机、生产 Catalog/HDFS/真实数据、长稳泄漏和等资源性能仍需独立验收，因此当前结论是“专用 Trino 484 只读集群的高完成度兼容 Worker”，不是无条件企业生产平替。完整 Gate、证据身份和灰度顺序见 [企业发布准出清单](release-readiness.md)。

本章节只记录设计落点和边界。运行状态、Artifact 和测试数字以 [兼容性矩阵](compatibility.md) 与内部证据报告为准；文档提交会触发新的精确 SHA CI，旧 Run 的成功不能迁移到新 SHA。

这套方案的改动全部落在 DuckWorker 进程内。`code/trino` 保持 Trino 484 官方发布提交 `e2d50bb733e193607c44be84ad80ce2430ba1d01`，本地分支为 `codex/trino-484`，工作树干净。DuckWorker 只实现 Trino 484 已公开的 Worker 线协议，不修改 Coordinator 的 SQL 解析、Catalog、优化器、Stage 切分或调度逻辑。

| 设计问题 | DuckWorker 改动落点 | 复用或兼容的 Trino 合同 |
|---|---|---|
| 进程启动和依赖装配 | [`main.cpp`](../src/server/main.cpp) 的 `main()` | 命令行只配置 DuckDB、Catalog、端口、资源、TLS 和功能开关。 |
| 入站 Worker API | [`local_worker.cpp`](../src/server/local_worker.cpp) 的 `serve_local()` | `/v1/info`、`/v1/memory`、`/v1/task/{taskId}`、status、results、ACK 和 DELETE。 |
| 节点发现和内部认证 | [`trino_node.cpp`](../src/server/trino_node.cpp) 的 `TrinoNode::announce()` | Trino `/v1/announce`、内部 JWT、节点版本 `484` 和 TLS 配置。 |
| TaskUpdate 协议解码 | [`task_update.cpp`](../src/protocol/task_update.cpp) 的 `decode_iceberg_task_update()` | `TaskUpdateRequest`、`PlanFragment`、`splitAssignments`、`outputIds` 和凭据字段。 |
| Fragment 绑定和能力分类 | [`fragment.cpp`](../src/plan/fragment.cpp) 与 `src/plan/{node,expression,function,operator,type}` | Trino PlanNode、Expression、Function、Operator、TypeSignature 和 OutputLayout。 |
| Split 准入和增量合并 | [`split_queue.cpp`](../src/task/split_queue.cpp) 的 `SplitQueue::apply()` | Iceberg split 与 `RemoteSplit` 的形状、去重、封口和分区归属。 |
| Task 执行和状态机 | [`scan_task.cpp`](../src/task/scan_task.cpp) 的 `ScanTask::update()`、`step()` 和 `fetch_remote_page()` | TaskInfo、TaskStatus、`REMOTE_TASK_ERROR`、错误码和 Task 实例身份。 |
| Page 编解码 | [`bigint_page.cpp`](../src/protocol/bigint_page.cpp) 与 [`result_http.hpp`](../src/protocol/result_http.hpp) | Trino Block 物理编码、单 Page 布局和 `application/x-trino-pages` framing。 |
| Direct Exchange 客户端 | [`direct_exchange_client.cpp`](../src/exchange/direct_exchange_client.cpp) 的 `fetch_remote()` | Trino Direct Exchange GET、token、响应头、EOS、ACK 和 DELETE。 |
| 输出缓冲 | [`result_buffer.cpp`](../src/exchange/result_buffer.cpp) 与 [`broadcast_buffer.cpp`](../src/exchange/broadcast_buffer.cpp) | `ResultBuffer` 的固定分区、ARBITRARY 和 BROADCAST 消费者合同。 |
| Iceberg 读取 | `src/iceberg/` 与 [`parquet_scan.cpp`](../src/iceberg/parquet_scan.cpp) | Iceberg v2、Parquet 字段 ID、split 范围、position delete 和分区值。 |
| DuckDB 执行适配 | `src/engine/` 与 `src/task/` | DuckDB 是本地执行引擎，不暴露给 SQL 客户端，也不改变 Coordinator 生成的计划语义。 |

没有 Trino 侧补丁时，Coordinator 仍按原版流程生成计划并向 DuckWorker 下发任务。DuckWorker 能接入的前提是它对 Trino 484 线协议、Page 字节布局、错误码和输出缓冲语义保持兼容。超出当前白名单的 Fragment 会在注册模式形成稳定的 `FAILED` Task，不会静默返回错误结果。

因此“不改 Trino 也能支持”的准确含义是，不改 Trino 源码即可接入已冻结的 Trino 484 专用只读集群。它不表示任意 Trino 版本、任意 Connector 或任意 SQL 形态都已兼容。升级 Trino 版本时必须重新取得真实 TaskUpdate、Page oracle 和端到端路由证据。

## 关键方案取舍

企业级架构评审需要同时保留目标方案、备选方案和拒绝理由。以下决策描述当前代码的真实边界，不把未来增强写成已实现能力。

| 决策 | 当前选择 | 比较过的方案 | 选择理由与代价 |
|---|---|---|---|
| Coordinator 与 Worker 边界 | 复用原版 Trino 484 Coordinator，DuckWorker 只实现 Worker 线协议。 | 修改 Trino，把计划直接编译成 DuckDB SQL；另建独立 SQL 网关。 | 不改 Trino 可保留解析、Catalog、优化、权限和调度合同，降低跨版本分叉。代价是必须逐 Fragment 兼容 Trino JSON、Block 和错误语义，能力由真实计划样本驱动。 |
| 计划解析结构 | 分成协议解码、Fragment 绑定和执行 lowering 三层，按节点、表达式、函数、运算符、类型分类。 | 建立单一 `PlanParser` 或通用函数注册表；直接把 Fragment JSON 转成 DuckDB SQL。 | 三层边界能分别管理 JSON 生命周期、Trino 签名和执行所有权。代价是没有一个按名称分发的总 Parser，新增能力需要沿真实调用链补齐绑定和测试。 |
| 执行引擎 | 在 C++ Worker 进程内嵌固定版本 DuckDB，同时保留专用 Join、聚合、排序、窗口和扫描路径。 | 只使用 DuckDB SQL；只实现专用 C++ 算子。 | 内嵌 DuckDB 可复用 Parquet、类型、聚合、溢写和 pipeline 能力，专用路径覆盖 Trino 中间状态和 Direct Exchange。代价是必须显式管理 DuckDB 连接、chunk 视图、内存预算和开关化 pipeline。 |
| Task 状态与迁移 | Task、split、DuckDB 连接、临时表和 token 水位归原 Worker 进程，不做在途迁移。 | 把 Task 状态外置并支持 Worker 接管；由 Coordinator 重放整个 Task。 | 当前方案生命周期简单，能保证 Page、字符串视图和执行状态一致。代价是 `retry-policy=NONE` 下 Worker 掉线会使在途查询失败，只能保证替代 Worker 承接新查询。 |
| 输出交换 | 兼容 Trino ResultBuffer、BroadcastBuffer、Direct Exchange token、ACK 和 DELETE。 | 自定义更简单的 Worker 间协议；只支持 Coordinator 拉取结果。 | 兼容 Trino 484 的调度和交换路径，允许 DuckWorker 与原版 Worker 混跑。代价是必须处理 token 回退、失败水位、实例 identity、白名单和 EOS 清理。 |
| 安全与传输 | 复用 Trino 内部 JWT，支持可选 TLS 和 Exchange peer IPv4 白名单，对象存储凭据由部署注入。 | 自签认证体系；在协议中传递长期对象存储密钥。 | 与 Trino 内部通信模型一致，避免把 Catalog 凭据下发到 Worker 或写入日志。代价是生产密钥管理、证书 SAN、truststore 和网络策略仍需目标环境验收。 |
| 验证策略 | 用真实 Trino 484 TaskUpdate、Java Page oracle、Java Worker 差分、双 Worker Compose 和 Artifact 内容断言分层验证。 | 只做单元测试或只看 HTTP 200。 | 协议兼容性必须由真实计划和字节布局证明。代价是 CI 成本高，且单机 fixture 不能替代跨主机、生产数据和长稳验收。 |
| 文档与注释合同 | 架构、HTTP、计划解析、能力矩阵和发布准出分文档维护，公开头文件说明所有权、生命周期、异常和锁边界。 | 把所有结论集中在一个长篇 README；只给函数加一行名称复述。 | 新 Agent 可以按调用链恢复事实，评审能区分稳定合同和实现细节。代价是需要链接 Gate、token 等价审计和定期核对代码锚点。 |

## 目录职责

| 目录 | 职责 |
|---|---|
| `src/server` | HTTP 入站服务、JWT/TLS、节点注册、Task 路由、生命周期和运维指标。 |
| `src/protocol` | Trino JSON、TaskUpdate、输出缓冲、Page/Block 编解码和 HTTP token 合同。 |
| `src/plan` | `PlanFragment` 绑定，按节点、表达式、函数、运算符和类型拆分。 |
| `src/iceberg` | Iceberg split、Parquet 投影、删除文件、分区值和 DuckDB Parquet 扫描。 |
| `src/engine` | DuckDB 连接、流式 pipeline、RemoteSource 表函数、临时表、内存预算和错误映射。 |
| `src/task` | Task 状态机、split 队列、调度、Join、聚合、排序、窗口和扫描执行。 |
| `src/exchange` | 远端页客户端、分区哈希、默认结果缓冲、广播缓冲和页回收。 |
| `tests` | CTest、HTTP 回放、Page oracle、Python 差分和 Runner。 |
| `deploy` | Compose、Trino 配置、Java reference、网络、TLS、S3 和 TPC-H 验证入口。 |

## TaskUpdate 在哪里解析

TaskUpdate 没有独立命名为 `PlanParser` 的单一类，解析过程分成协议解码和计划绑定两层。

1. HTTP 层在 `src/server/local_worker.cpp` 接收 `POST /v1/task/{taskId}` 的原始 JSON body。
2. `src/protocol/task_update.cpp` 的 `decode_iceberg_task_update()` 解码 `fragment`、`splitAssignments`、`outputIds`、会话内存参数和凭据字段。
3. `fragment` 是 Trino 序列化的 `PlanFragment` JSON。`src/plan/fragment.cpp` 的 `decode_bigint_scan_plan()` 读取根节点、输出布局、分区方式和来源，再分派到 `src/plan/node/`。
4. 表达式由 `src/plan/expression/parser.cpp` 绑定，函数由 `src/plan/function/` 校验，`$operator$...` 由 `src/plan/operator/binary.cpp` 校验，类型由 `src/plan/type/mapping.cpp` 映射。
5. 绑定结果是 `plan::BigintScanPlan`。这个名称保留自早期 BIGINT 扫描，当前也承载 Join、聚合、窗口、集合运算和 RemoteSource 计划。

首包必须包含 `fragment`。`ScanTask` 构造时完成一次绑定，后续更新只携带 split 或输出缓冲变化。后续包省略 `fragment` 时复用首包计划；如果重发 fragment，协议层比较序列化内容，不一致则拒绝更新。

计划绑定异常分成两类。JSON、Task ID、输出缓冲、凭据和增量更新合同错误仍在 HTTP 层同步返回 `400`。`plan::UnsupportedFragment` 表示 Fragment 已被识别但当前算子或函数语义未实现；在 Trino 注册模式下，HTTP 层用专用 `TaskEntry` 登记终态 `FAILED`，再返回 `200 TaskInfo`。该终态的 `TaskStatus` 使用 `XDuckDBUnsupportedFragment` 和 `REMOTE_TASK_ERROR` / `65542`，后续 GET 保持同一错误码。本地回放模式不注册 Coordinator，因此继续让异常以 `400` 暴露给开发者。

详细字段合同见 [开发指南](../CONTRIBUTING.md#taskupdate-调用链)。
解析分层、`PlanParser` 命名边界、表达式/函数/运算符/类型分类和错误分流见 [TaskUpdate 与计划解析合同](plan-parsing.md)。

## 单个 Task 的生命周期

```text
POST TaskUpdate 首包
  → 校验/解码 TaskUpdate
  → 构造 ScanTask 并绑定 BigintScanPlan
  → SplitQueue 登记 Iceberg/Remote split
  → Scheduler 安排首次 step

后续 POST TaskUpdate
  → 复用 ScanTask 和已绑定计划
  → SplitQueue 去重并加入新 split
  → 版本化 OutputBuffers 更新分区或广播消费者

执行
  → Iceberg split 打开 ParquetScan
  → Remote split 由取页线程通过 Direct Exchange 拉取
  → DuckDB pipeline 或专用算子计算
  → 结果按 HASH/ARBITRARY/BROADCAST 写入 Buffer

收尾
  → noMoreSplits + 所有远端 EOS + 输出排空
  → Task FINISHED
  → 消费者 ACK/DELETE 后回收页和连接资源
```

`SplitQueue` 只负责 split 去重、封口和待执行项。已经从队列取出的 split、正在进行的 HTTP 请求和远端 EOS 由 `ScanTask` 跟踪。`input_complete()` 为真不代表 Task 已经完成，只代表没有新的待取 split。

容量保护区分两个集合。`work_` 是尚未弹出的待执行项，容量随 `try_pop()` 释放；`Source.seen` 保存所有已接受 Split 的 sequence 到 SHA-256 内容指纹，因此累计指纹数量和表项容量不会在弹出后释放。完整 Split 对象在弹出后由 `ScanTask` 的在途结构接管，`seen` 不继续复制长路径、删除文件和分区 Block。`SplitQueue::apply()` 先完成来源、sequence、内容指纹和封口校验，再计算本批新增量与容量，最后才提交 `seen` 和 `work_`。超限时整批拒绝，并按恢复语义分型：当前积压导致的 pending 拥塞映射为 `503 split_queue_capacity`、`Retry-After: 1`，Coordinator 可在消费后用同一 TaskUpdate 重试；单批超过空队列上限或 tracked 生命周期额度映射为 `413 split_queue_batch_too_large` 或 `413 split_queue_tracked_limit`，不返回 `Retry-After`。pending 元数据字节是保守估算，用于限制路径、删除文件和分区 Block 等协议对象；tracked 字节按固定指纹表项估算，二者都不等同于 Parquet 文件字节或 DuckDB 扫描内存。

注册模式维护独立的 Coordinator 控制面租约。POST TaskUpdate、GET Task、GET TaskStatus 和 DELETE Task 会刷新 `TaskEntry::last_control_heartbeat`；结果页 GET、ACK 和结果缓冲 DELETE 不刷新，因为这些请求通常来自下游 Worker 的 Exchange 数据面。生命周期线程按配置周期检查非终态 Task，默认 120 秒未收到控制面访问时调用 `ScanTask::fail_abandoned()`，释放 DuckDB 连接、Split、算子和页面资源，并发布 Trino 484 `ABANDONED_TASK` / `65553`。终态记录仍保留 5 分钟供 Coordinator 读取，随后才从注册表删除。设置 `XDUCKDB_TASK_CONTROL_LEASE_TIMEOUT_SECONDS=0` 可关闭该回收，但生产部署不建议关闭。

调度反馈也沿同一所有权边界生成。`SplitQueue::snapshot()` 在队列锁内复制仍在 deque 中的
数量；`ScanTask::split_scheduler_snapshot()` 再把已弹出但尚未开始的
`local_splits_`、正在执行的本地扫描或聚合、等待/重试的 `remotes_`，以及正在接收响应的
`remote_response_`/`prefetched_response_` 合并成 TaskStatus 快照。每个工作项按一个
partitioned driver 计数，weight 累加协议解析出的 Trino 484 raw value，缺失时使用标准值
`100`。同一 sequence 重放若权重变化会被 `SplitQueue` 拒绝；远端响应从 `remotes_`
移到 `RemoteResponse` 后仍随输入保留权重。快照总和超过 `long` 上限时饱和到
`INT64_MAX`，防止有符号溢出；该边界不改变重放冲突判断。输出阻塞时间由
`TaskWire` 记录累计区间和当前连续区间，HTTP 状态输出时再叠加尚未结算的时间段。

## 线程和锁边界

| 执行单元 | 主要职责 | 所有权边界 |
|---|---|---|
| HTTP 线程池，默认 8 | 解析请求、认证、读写 Task 状态、返回 Page 和 ACK。 | 最多 4 个请求可在锁等待中阻塞，网络等待期间不能持有 Task 状态锁。 |
| Compute 线程池，固定 2 | 推进 `ScanTask::step()`、DuckDB pipeline、本地扫描和算子。 | 同一 Task 任一时刻只由一个执行路径推进。 |
| Remote fetch 线程池，固定 4 | 对 RemoteSplit 发起 GET、解码响应、写入输入流。 | 取页调用使用独立重试和进度计时。 |
| Prefetch 线程池，开启时为 2 | 为无序分区 Join 提前读取一个有界响应。 | 每个 Task 最多保留一份预取响应。 |
| Scheduler | 按状态和延迟把作业提交到上述线程池。 | 调度作业不在调度锁内执行。 |

Task 状态由 `ScanTask` 的状态锁保护。HTTP 层需要读取快照时在锁内复制必要状态；执行远端网络请求时释放锁，避免慢生产者阻塞状态轮询、取消和 ACK。DuckDB 连接归具体 Task 的计算路径所有，不跨 Task 共享。进程级 DuckDB 实例和配置可以共享，但连接、临时表和 pipeline 不共享。

`Executor` 是 Task 侧的延迟作业调度器。作业在调度锁内只完成出队，实际回调在锁外执行，因此一个慢扫描或远端等待不会阻塞其他作业的提交和停止。`stop()` 先禁止新作业并清空尚未开始的作业，再 join 工作线程；已经取出的回调必须返回后，`Executor` 才允许析构。回调捕获的 Task、buffer 和连接所有权由 `ScanTask` 或 HTTP 生命周期 owner 保证，不能依赖调度器延长这些对象的寿命。

## 数据如何流过执行器

### 本地 Iceberg 扫描

Coordinator 选择快照和 split。Worker 按 split 中的文件路径、半开区间、字段 ID、分区值和删除文件读取。`ParquetScan` 使用固定 DuckDB 版本的 Parquet 能力读取投影列，`mapping.hpp` 决定逻辑类型和 Trino Block。字符串视图只在当前批次或下一次读取前有效。

### RemoteSource

远端 Page 到达后，`RemotePageStream` 将响应体切分为连续 Trino Page，校验页数和物理布局，再通过 DuckDB 表函数交给 pipeline。共享 `State` 保存当前 body、`string_view` 页切片、解码列、DuckDB `InterruptState` 和完成标记。DuckDB 执行线程在锁内推进数据，无数据时保存等待点并返回 `BLOCKED`；取页线程在同一把锁内替换 body 和页切片，释放锁后调用 `Callback()`，避免持锁唤醒。每个计划输入使用独立 channel 和独立等待状态。析构先从 DuckDB 连接的 `ClientContextState` 移除注册，再释放 `shared_ptr<State>`；Task 的串行生命周期保证没有后续 DuckDB read 访问该通道。

### 算子路径

普通计划由 `ScanTask` 中的扫描、Join、聚合、排序和窗口组件组合执行。受支持且显式开启的路径可以把更多工作交给单条 DuckDB SQL，例如扫描聚合、FINAL 聚合和 Join pipeline。开关只改变执行实现，不改变 Trino 计划合同和结果语义。

### 输出和交换

- `ResultBuffer` 用于默认或固定分区输出，token 从 0 开始。
- `BroadcastBuffer` 为每个消费者维护 token 和确认位置，共享页只在所有消费者越过前缀后回收。
- `ReadResult` 中的空页配合 `complete=false` 表示暂时无数据，不表示 EOS。
- 下一次 GET 或显式 ACK 会确认 token 之前的页前缀。
- `DELETE` 关闭缓冲；Task 取消或失败时 abort/destroy 释放内存。

默认 `ResultBuffer` 使用单一 token 水位。`read()` 在同一把锁内执行隐式 ACK、推进 `first_token_`、复制返回页并记录 `next_token`，因此 GET 响应中的水位和实际回收的连续前缀一致。旧 token 幂等返回当前空读位置；超过已发布范围的 token 抛协议错误。`finish()` 只封闭生产，不删除已发布页；`destroy()` 是终止路径的强制回收，HTTP/Task 锁必须保证没有并发 GET、ACK 或读取仍在使用该对象。

`BroadcastBuffer` 共享一份页存储，但为每个消费者保存独立 token 和关闭状态。`validate_update()` 只接受前进版本或旧版本重放，最终配置不得删除已有消费者；未封口时允许新消费者加入，封口后严格按配置校验。共享页只在最终配置到达且所有未关闭消费者越过同一前缀后回收，回收水位取这些消费者 token 的最小值。`close()` 后该消费者不再阻挡回收，`abort()` 立即清空共享页并关闭已知消费者，使后续读取返回终止状态而不是继续等待。

## 内存和失败合同

资源需要按不同执行边界分别核算，不能把这些数字直接相加后视为容器总内存：

1. DuckDB 实例 `memory_limit` 管理 Buffer Manager 和可驱逐缓存。
2. TaskUpdate 的 Query 内存份额映射到每个 DuckDB Connection 的 `operator_memory_limit`，约束排序、Hash 聚合、DISTINCT、Window 等读取算子额度的中间状态。多个 Connection 分别记账，不是跨连接共享总额；它也不覆盖全部 DuckDB 分配路径。
3. 可选的 `XDUCKDB_DUCKDB_ALLOCATION_BYTES` 通过自定义分配器限制 DuckDB 物理分配。
4. Exchange Page 池限制已保留的序列化 Page，`/v1/memory` 只报告这部分 Query/Node Page 账本。
5. HTTP 响应临时副本、线程栈、运行库和 RSS 属于进程总占用，需要用 cgroup 或进程指标核对。

资源错误通过 `ResourceLimitExceeded::Kind` 区分 Worker Exchange、DuckDB 内存、DuckDB spill、上游 Exchange 和上游 spill。Task 进入失败状态后仍保留可诊断的状态和计时，HTTP 错误码与 Trino Task 失败头用于 Coordinator 传播。

Direct Exchange 读到 `X-Trino-Task-Failed: true` 后会先保留该终态分支并回读上游 `TaskStatus`，再执行普通成功响应的 `current == token` 校验。生产者因内存或 spill 限制释放 retained pages 时，失败响应的水位可能停在隐式 ACK 到达前，因此 `failed=true` 允许 `current` 落后于请求 token。只有 task ID、task instance 和 `FAILED/FAILING` 状态均匹配时才采信 `failures[0]`。`REMOTE_TASK_ERROR` 被转换为 `exchange::UpstreamTaskFailure`，由调度器写入下游 Task 的 `XDuckDBUpstreamTaskFailure`，同样返回 `REMOTE_TASK_ERROR` / `65542`。资源类错误继续映射为对应资源错误码，例如 `EXCEEDED_LOCAL_MEMORY_LIMIT/131079` 映射为 `upstream_memory`。实例不匹配、状态未终态、错误码未知或状态响应超限的普通失败，收敛为带具体本地原因的 `GENERIC_INTERNAL_ERROR` / `65536`，避免次生的 `Trino RemoteSource producer failed` 覆盖首个根因。

传输层对 408、429、502、503、504 等可重试状态使用同一 token 重试。正常的未完成空页会刷新无进展计时；连续无进展超过阈值时返回 `PAGE_TRANSPORT_TIMEOUT`。404、协议不匹配和永久认证错误不做无界重试。

## 取消、停机和恢复边界

Coordinator 主动 DELETE 与租约超时走不同但兼容的终态路径。默认 DELETE 使用 `abort=true`，Task 进入 `ABORTED`；`?abort=false` 走协作式 `CANCELED`。控制面租约超时表示 Coordinator 已不再访问该 Task，Worker 将其收敛为 `FAILED`，错误码固定为 `ABANDONED_TASK`，使 Coordinator 的 `HttpRemoteTask` 能按放弃任务处理并释放调度状态。

收到 `SIGTERM` 或 `SIGINT` 后，Worker 在 `/v1/info` 报告 `SHUTTING_DOWN`，停止接受新 Task，但已登记 Task 仍可更新、取页、读取和确认。排空完成后关闭 HTTP、调度、DuckDB 和缓冲资源。

当前验证合同使用 `retry-policy=NONE`。Worker 掉线会使在途查询失败；替代 Worker 注册后，新查询可以恢复。在途 Task 不能迁移到另一个 Worker 接续，因为 Task 计划、split 状态、DuckDB 连接和输出 token 都属于原进程。

## 扩展新计划形态的顺序

1. 用原版 Trino 484 生成真实 `EXPLAIN (TYPE DISTRIBUTED)` 和 TaskUpdate。
2. 在 `src/plan/node`、`expression`、`function`、`operator`、`type` 中绑定合同。
3. 在执行层明确连接、字符串视图、页所有权、锁和失败路径。
4. 补齐接受和拒绝用例，覆盖 NULL、重复行、类型精度、分区路由和 EOS。
5. 运行聚焦 CTest、Python 差分和必要的双 Worker E2E。

新类型必须同时检查 Iceberg 逻辑类型、DuckDB 存储类型、Trino Block 物理编码和 HASH/比较语义。仅在某一层“能编译”不代表计划可正确执行。
