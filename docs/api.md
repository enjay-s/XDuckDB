# DuckWorker HTTP 接口合同

本文描述当前 DuckWorker 源码暴露的 HTTP/HTTPS 接口。接口目标是兼容原版 Trino 484 的节点发现、TaskUpdate、Task 状态和 Direct Exchange 结果协议，不是另一套自定义 Worker API。

能力范围、已验证版本和生产边界以[兼容性矩阵](compatibility.md)为准。运行参数和故障处置见[部署与运维](operations.md)，请求从解码到执行的调用链见[架构与执行合同](architecture.md)。

## 适用模式

| 模式 | Task 路径 | 认证 | 用途 |
|---|---|---|---|
| 注册模式 | `/v1/task/{taskId}` | 除节点发现及就绪探针外校验 `X-Trino-Internal-Bearer` | Coordinator 和其他 Worker 的正式互操作 |
| 本地回放模式 | `/v1/task/local` | 不启用 JWT | `tests/replay_trino_scan.py` 和本地组件测试 |

## 接口速查

| 方向 | 方法和路径 | 代码入口 | 主要调用方 |
|---|---|---|---|
| 入站 | `GET /v1/info` | `local_worker.cpp` 的路由注册 | Coordinator 节点发现 |
| 入站 | `GET /readyz` | `local_worker.cpp` 的路由注册 | 部署系统检查注册状态 |
| 入站 | `GET /v1/memory` | `local_worker.cpp` 的路由注册 | Coordinator 内存观测 |
| 入站 | `GET /v1/xduckdb/metrics` | `local_worker.cpp` 的路由注册 | 运维指标采集 |
| 入站 | `POST /v1/task/local` | `local_worker.cpp` 的 `route = "/v1/task/local"` 分支 | `tests/replay_trino_scan.py` 和本地组件回放 |
| 入站 | `POST /v1/task/{taskId}` | `local_worker.cpp` → `task_update.cpp` → `fragment.cpp` | Trino Coordinator |
| 入站 | `GET /v1/task/{taskId}`、`/status` | `local_worker.cpp` 的状态路由 | Coordinator Task 轮询 |
| 入站 | `GET /v1/task/{taskId}/exchange-timing` | `local_worker.cpp` 的诊断路由 | 本地诊断和 Runner 证据 |
| 入站 | `GET /v1/task/{taskId}/results/{buffer}/{token}` | `local_worker.cpp` → `ScanTask::results()` | 下游 Worker 或 Trino Worker |
| 入站 | `GET .../acknowledge` | `local_worker.cpp` → `ScanTask::acknowledge()` | 下游消费者 |
| 入站 | `DELETE .../results/{buffer}` | `local_worker.cpp` → Result/Broadcast Buffer | 下游消费者和 Coordinator 清理 |
| 入站 | `DELETE /v1/task/{taskId}` | `local_worker.cpp` → `ScanTask::cancel()` | Coordinator 取消或清理 |
| 出站 | `POST /v1/announce` | `trino_node.cpp` 的 `TrinoNode::announce()` | DuckWorker → Coordinator |
| 出站 | `GET /v1/task/{taskId}/results/{buffer}/{token}` | `direct_exchange_client.cpp` 的 `fetch_remote()` | DuckWorker → 上游 Worker |
| 出站 | `GET /v1/task/{taskId}/status` | `direct_exchange_client.cpp` 的终态复核 | DuckWorker 核验上游失败 |
| 出站 | `DELETE /v1/task/{taskId}/results/{buffer}` | `direct_exchange_client.cpp` 的 EOS 清理 | DuckWorker 关闭上游缓冲 |

注册模式由 `TrinoNode` 构造参数启用。HTTPS 只有在证书、私钥和 CA 三项同时配置时启用，服务端使用证书和私钥，出站客户端使用 CA 校验 Coordinator 或生产者。

## 认证和传输

入站认证头为：

```http
X-Trino-Internal-Bearer: <HS256 JWT>
```

JWT 使用 Trino 484 内部通信共享密钥经 HKDF-SHA256 派生的密钥签名。Worker 校验 `alg=HS256`、签名、过期时间和非空 `sub`。认证失败返回 `401`。

结果接口还依赖 Task 实例 ID 和页序列头。调用方不能只根据 HTTP 200 判断数据属于当前 Task 实例，必须校验响应头。

HTTP 入站请求体上限为 1 MiB。`invalid_argument` 和 token 越界映射为 `400`，未预期异常映射为 `500`；HTTP 层异常处理不会把完整内部堆栈返回给调用方。

## 节点和运维接口

| 方法和路径 | 访问者 | 成功响应 | 合同 |
|---|---|---|---|
| `POST /v1/announce` | Worker → Coordinator | `2xx` | 由 `TrinoNode::announce()` 调用，请求体是 Worker endpoint 文本，携带内部 JWT。它不是 Worker 自身监听的路由。 |
| `GET /v1/info` | Coordinator/发现组件 | `200 application/json` | 返回 `nodeId`、`state`、`nodeVersion.version=484`、`environment`、`coordinator=false`。停机时状态为 `SHUTTING_DOWN`。 |
| `GET /v1/memory` | Coordinator/运维 | `200 application/json` | 返回 Exchange Page 池上限、保留字节、Query/Task 预留分项。不代表 DuckDB Buffer Manager、RSS 或 cgroup 总内存。 |
| `GET /v1/xduckdb/metrics` | 运维 | `200 application/json` | 需内部认证。返回 `task_http_503`、`task_http_413`、`task_lifecycle` 分类计数、预取在途字节，以及可选 DuckDB 分配器额度。 |

注册模式的节点发现 `/v1/info` 和精确路径 `GET /readyz` 无需内部 JWT。其余路由保留认证。
就绪探针返回空正文及 `Cache-Control: no-store`。最近一次注册成功且距完成不足 15 秒、节点未排空时返回 200。
首次确认前、最近一次失败、状态过期或进入排空后返回 503。探针只读本地状态，不发起注册或改变调度。
此处的 503 不计入 Task 拒绝指标。本地回放模式不提供该探针。

## TaskUpdate 和状态

### `POST /v1/task/{taskId}`

创建或更新 Task。

首包必须包含 `fragment`，其值是 Trino `PlanFragment` JSON。服务端在构造 `ScanTask` 时完成协议解码和计划绑定。后续包通常只包含 `splitAssignments`、`outputIds` 和封口信息，可以省略 `fragment`。

| 结果 | 语义 |
|---|---|
| `200` | Task 已创建或更新，响应体为 Trino `TaskInfo` JSON。 |
| `400` | Task ID、TaskUpdate JSON、输出缓冲、凭据或请求合同不合法。响应体是可诊断文本。 |
| `401` | 内部 JWT 缺失、过期或签名错误。 |
| `413` | 单个 Split 批次超过空队列可容纳的数量或元数据上限，或 Task 生命周期内累计指纹额度已耗尽。原因通过 `X-XDuckDB-Unavailable-Reason` 返回，不附带 `Retry-After`。 |
| `503` | 活跃 Task、保留 Task、锁等待、待登记实例、停机准入或可随消费释放的 Split 队列积压。可恢复容量原因通过 `X-XDuckDB-Unavailable-Reason: split_queue_capacity` 返回，并附带 `Retry-After: 1`。 |

相同 `taskId` 的重复 POST 复用已登记 Task。重复发送 `fragment` 时，协议层要求内容一致。更新通过 Task 状态锁串行应用，随后调度器安排执行。

Split 容量采用两层保护。待执行容量随 `try_pop()` 释放，用于限制 Coordinator 瞬时下发速度和慢消费积压。已见 Split 的数量与 SHA-256 内容指纹容量保留到 Task 取消或终态清理，因为相同 `sequenceId` 和内容的 TaskUpdate 重放仍依赖 `seen` 去重。完整 Split 只在待执行队列和执行路径中保留，`seen` 不继续持有路径、删除文件或分区 Block 字符串。容量检查在整批校验之后、任何 `seen` 或 `work` 提交之前执行，因此超限批次不会部分入队。

容量拒绝按恢复语义分类。当前队列已有积压、但同一批在空队列中可以放入时，返回 `503 split_queue_capacity`、`Retry-After: 1` 和 `{"retryable":true}`，Coordinator 可在 Worker 消费后用同一 TaskUpdate 幂等重试。单个新批次本身超过空队列的数量或元数据上限时，返回 `413 split_queue_batch_too_large` 和 `{"retryable":false}`；累计 tracked 数量或指纹字节达到 Task 生命周期上限时，返回 `413 split_queue_tracked_limit` 和 `{"retryable":false}`。后两类原样重发不会恢复，需要 Coordinator 拆小批次、提高 Worker 配置或结束当前 Task。Trino 484 的 `SimpleHttpResponseHandler` 只把 `503` 当作可失败重试，非 503 会立即走 `fatal`；因此不改 Trino 时，`413` 会快速暴露容量合同，不会产生无意义退避，但自动拆批仍需要上游能力或部署配置闭合。

已识别为 Trino Fragment、但当前 Worker 不具备执行语义的计划不在首包同步返回 `400`。注册模式会返回 `200 TaskInfo`，并把 Task 登记为 `FAILED`；`TaskStatus.failures[0].errorCode` 固定为 `REMOTE_TASK_ERROR` / `65542` / `INTERNAL_ERROR`，失败类型使用 `XDuckDBUnsupportedFragment`。这样 Coordinator 的状态轮询和重试看到的是同一个终态，不会把计划能力缺口误判成请求格式错误。本地 `/v1/task/local` 回放模式仍保留同步 `400`，方便开发时直接看到绑定异常。

执行阶段若确认上游 Task 已返回 `REMOTE_TASK_ERROR`，下游 Task 保留同一错误码和首个上游原因，失败类型为 `XDuckDBUpstreamTaskFailure`。实例、Task ID 或状态不匹配、错误码无法核验时，下游按本地执行失败收敛为 `GENERIC_INTERNAL_ERROR` / `65536`，错误消息包含已分类的本地原因，但不复制上游完整报文。

### `GET /v1/task/{taskId}`

读取完整 `TaskInfo`。支持 `X-Trino-Current-Version` 进行短轮询。若版本未变化且请求获得等待额度，服务端最多等待约 200 ms；锁繁忙时可返回已发布的原子快照。

### `GET /v1/task/{taskId}/status`

读取 `TaskStatus`，语义与完整 TaskInfo 相同，但响应更小，适合 Coordinator 高频轮询。

`TaskStatus` 的调度字段按 Worker 当前持有的真实 split 工作项生成。`queuedPartitionedDrivers`
包含 `SplitQueue` 中尚未弹出的 split，以及已经弹出但仍在 `local_splits_` 等待打开
Parquet 或聚合执行器的本地 split。`runningPartitionedDrivers` 包含正在执行的本地
`scan_`/`scan_aggregation_`、等待或取页的 `remotes_`，以及已从 `remotes_` 移出但仍在
网络响应中的 `remote_response_`/`prefetched_response_`。协议层读取
`connectorSplit.splitWeight` 的裸整数 raw value；缺失时按 Trino 484
`SplitWeight.standard()` 的 `100` 处理。metadata `Split.splitWeight` 与
`connectorSplit.splitWeight` 同时出现时必须一致，非正整数或非整数按请求合同错误处理。
状态快照累加值超过 `long` 上限时饱和为 `Long.MAX_VALUE`，避免溢出成负数；同一
sequence 的权重重放一致性仍按精确值校验。
Coordinator 的 `HttpRemoteTask` 还会叠加自身未确认 split，不能把 Worker 上报值与
Coordinator 侧计数重复相加。

完整 `TaskInfo.stats` 当前真实输出输出阻塞时间、本地 Parquet 物理输入指标，以及普通
Parquet Source 实际返回 Page 的 processed input 指标。
`outputBlockedTime` 累计 `TaskWire.output_blocked` 和当前仍处于 output blocked 的连续
区间；`totalBlockedTime` 目前只有这一个已准确测量的 owner，因此两者相等。
`blockedReasons` 保持空数组，避免在没有 memory waiting 等分类采样时伪造阻塞原因。

物理输入字段采用有限的 Worker footer 口径：

| 字段 | 当前来源 | 语义边界 |
|---|---|---|
| `physicalInputDataSize` | `parquet_metadata.total_compressed_size` | 只汇总选中 row group 中投影、谓词和 LIKE 实际需要的叶子列压缩块；不包含 footer、tail、元数据、网络读取、预读或缓存读取。 |
| `physicalInputPositions` | `parquet_metadata.row_group_num_rows` | 汇总选中 row group 的物理行数，发生在谓词过滤和删除位置应用之前。 |
| `physicalInputReadTime` | `steady_clock` 采样 | 普通 `ParquetScan` 只累计 `duckdb_fetch_chunk()`；扫描聚合路径累计整个 `QueryPipeline::step()`，包含聚合推进，不能等同于 Trino `AbstractParquetDataSource` 的系统读取时间。 |
| `processedInputDataSize` | 实际返回 Page 的 Trino Block 逻辑载荷 | 普通本地 `ParquetScan` 按 `PageSourceOperator` 返回 Page 的口径累计；固定宽度列按位置计费，VARCHAR 为每位置 5 字节加非空字符串长度，不包含 Page/Block 序列化头和 framing。 |
| `processedInputPositions` | 实际返回 Page 的位置数 | 累计谓词、LIKE 和位置删除之后的本地 Source 返回行数；identity 分区列属于返回 Page，也计入该口径。 |

identity 分区列的值来自 TaskUpdate，不读取 Parquet 列块，因此不计入
`physicalInputDataSize`。多个 split 或多个活动扫描关闭时按 Task 累计，已关闭扫描和
当前活动扫描的快照合并后输出。processed 字段只覆盖普通本地 Parquet Source 实际返回的
Page；扫描聚合下推直接执行聚合 SQL，远端 Exchange 也不产生本地 Source Page，因此这两条
路径保持零值，不能把聚合输出或网络输入冒充 processed input。spill、GC、memory waiting
reason、完整 Query 内存硬隔离和 Trino DataSource 全口径读取字节仍未闭合，上述字段不能
当作完整 Trino TaskStats 等价计量。

### `GET /v1/task/{taskId}/exchange-timing`

只读诊断接口。Task 已结束时返回交换计时 JSON；Task 仍在运行返回 `409`，Task 不存在返回 `404`。

## 结果页接口

### `GET /v1/task/{taskId}/results/{buffer}/{token}`

从指定输出缓冲读取从 `token` 开始的页。

| 状态和头 | 含义 |
|---|---|
| `200`，`Content-Type: application/x-trino-pages` | 响应体包含一个或多个序列化 Trino Page。 |
| `204` | 当前没有可返回页，不代表 EOS。下一次请求仍应使用相同 `token`。 |
| `404` | Task 或 buffer 不存在，或 buffer 编号越界。 |

结果页 GET 即使未能立即取得 Task 锁，也返回 `204`，并携带当前实例、请求 token 和相同的 next token。该响应不推进 token、不确认页、不增加 `task_lock_wait_limit` 计数，目的是兼容 Trino Page 客户端只把 `200/204` 视为正常轮询响应。`503 task_lock_wait_limit` 用于 POST TaskUpdate、ACK、DELETE Task 等控制面路径，以及本地模式下无法降级为已发布快照的 TaskInfo 读取。

取得 Task 锁且当前没有页时，结果 GET 最多在条件变量上等待约 200 ms，等待期间释放 Task 锁；新页、EOS 或 Task 终态会提前唤醒。等待额度耗尽时立即返回当前快照或 `204`，不会把单次 HTTP 请求变成无界阻塞。

关键响应头：

```http
X-Trino-Task-Instance-Id: <instance>
X-Trino-Page-Sequence-Id: <requested-or-current-token>
X-Trino-Page-End-Sequence-Id: <next-token>
X-Trino-Buffer-Complete: true|false
X-Trino-Task-Failed: true|false
```

`X-Trino-Page-End-Sequence-Id` 是下一次应请求的 token。只有成功消费并确认页前缀后才推进。`X-Trino-Buffer-Complete=true` 表示缓冲已到 EOS；`X-Trino-Task-Failed=true` 表示生产者 Task 失败或中止。

普通 `200/204` 页面响应要求 `X-Trino-Page-Sequence-Id` 等于请求 token。`X-Trino-Task-Failed=true` 是终态错误通道：生产者释放缓冲后，响应水位可能停在未确认的旧 token，因此客户端先回读 `/status` 并核验 Task 身份和终态错误，不再用 token 水位覆盖权威错误。

请求可带 `X-Trino-Max-Size: <n>B|kB|MB` 限制单次响应大小。非法单位或非正数返回 `400`。

### `GET /v1/task/{taskId}/results/{buffer}/{token}/acknowledge`

确认 `token` 之前的页前缀。成功返回 `200`。ACK 用于释放广播缓冲中已被所有消费者越过的页；普通分区缓冲也可通过下一次 GET 隐式确认。

### `DELETE /v1/task/{taskId}/results/{buffer}`

关闭指定结果缓冲。Task 已存在时，服务端在 Task 锁内销毁对应缓冲并唤醒调度。Task 尚未登记时，注册模式会把合法 buffer ID 记入该 Task 的预登记关闭集合；首个 TaskUpdate 创建缓冲后立即应用关闭意图，因此不会发布关闭前编码的页。重复 DELETE 幂等返回 `204`。Task 存在但 buffer 未知或 buffer ID 越界时返回 `404`；预登记记录超过 128 个或 Worker 正在停机时返回 `503`。

多分区 HASH 或 ROUND_ROBIN 中，一个消费者关闭自己的分区不会终结其他分区。已关闭分区中后续编码或待发布的页会被丢弃，生产者不会因向 destroyed buffer 写页而失败；所有分区均关闭时，Task 按现有生命周期收敛为 `CANCELED` 或 `FINISHED`。BROADCAST 路径把早到关闭意图应用为对应消费者已关闭，共享页仍可供其他消费者读取。

## Task 删除和取消

### `DELETE /v1/task/{taskId}`

取消或清理 Task。默认 `abort=true`，立即中止执行并释放资源。`?abort=false` 用于协作式取消路径。成功返回当前 TaskInfo。

注册模式下若 Task 尚未登记，服务端会先创建一个终态取消记录，避免 Coordinator 的迟到 DELETE 得到不兼容的 404。

## 预登记实例兼容

Trino 484 可能先请求结果页，再发送首个 TaskUpdate。此时 Worker 为该 Task ID 保存一个短期随机实例 ID，并对 `token=0`、合法 buffer 的请求返回 `204` 和稳定实例头。首个 POST 创建 Task 时沿用该实例。

预登记记录最多 128 个，有效期 5 分钟。同一 Task 的实例 ID 和早到 buffer 关闭意图都保存在该记录中；超过上限返回 `503`，原因头为 `pending_task_limit`。首个 TaskUpdate 因 Split 容量等原因被拒绝时，预登记记录继续保留，Coordinator 重试成功后仍能应用同一关闭意图。

## 503 原因头

所有 HTTP 层准入拒绝都使用：

```http
X-XDuckDB-Unavailable-Reason: <reason>
```

当前原因值包括：

| reason | 含义 |
|---|---|
| `active_task_limit` | 活跃 Task 数达到 `XDUCKDB_MAX_ACTIVE_TASKS`。 |
| `retained_task_limit` | 含终态记录的 Task 注册表达到上限。 |
| `task_not_registered` | 注册模式下查询未知 Task。 |
| `task_lock_wait_limit` | 等待 Task 锁或长轮询额度超时。 |
| `pending_task_limit` | 结果页先到且预登记实例过多。 |
| `worker_shutting_down` | Worker 已进入停机排空，不接受新 Task。 |
| `split_queue_capacity` | 当前 pending 积压使新批次超过待执行容量，但消费后可恢复；响应携带 `Retry-After: 1`。 |
| `split_queue_batch_too_large` | 单个批次超过空队列可接受的数量或元数据上限；原样重试不可恢复。 |
| `split_queue_tracked_limit` | Task 生命周期内累计唯一 Split 或指纹字节达到上限；弹出不释放该额度，原样重试不可恢复。 |

`/v1/xduckdb/metrics` 返回 `task_http_503` 与 `task_http_413` 两类累计计数。503 组包含可恢复准入原因，413 组包含两个永久容量原因。另有 `http_queue_rejections` 记录 HTTP 入口队列拒绝的连接数。此时还没有解析路由，客户端可能看到连接断开，计数与 Task 的 503 分开。进程重启后各项清零。

`task_lifecycle.abandoned_tasks` 记录控制面租约超时后被收敛为 `ABANDONED_TASK` 的 Task 数。POST TaskUpdate、GET Task/TaskStatus 和 DELETE Task 刷新控制面租约；结果页 GET、ACK 和结果缓冲 DELETE 属于 Worker 间 Exchange 数据面，不单独续租。

## 出站 HTTP client

| 组件 | 入口 | 行为 |
|---|---|---|
| Coordinator 注册 | `server::TrinoNode::announce()` | 一次性同步 POST，连接和读取超时均为 2 秒，2xx 才成功。 |
| Direct Exchange | `exchange::fetch_remote()` | GET 结果页，校验白名单、TLS 配置、实例、token、序列和响应头；EOS 后 DELETE 缓冲。 |

可重试 HTTP 状态为 `408`、`429`、`502`、`503`、`504`。传输失败和这些状态由 Task 层按原 token 重试，并累计连续传输失败时间。`404`、协议头不匹配、TLS 身份错误、响应超限和永久认证错误不做无界重试。

## 实现锚点

| 主题 | 位置 |
|---|---|
| 路由注册和请求处理 | [local_worker.cpp](../src/server/local_worker.cpp) 的 `serve_local()` |
| TaskUpdate 解码 | [task_update.cpp](../src/protocol/task_update.cpp) |
| Fragment 绑定 | [fragment.cpp](../src/plan/fragment.cpp) |
| 节点注册和 JWT | [trino_node.cpp](../src/server/trino_node.cpp) |
| 远端页客户端 | [direct_exchange_client.cpp](../src/exchange/direct_exchange_client.cpp) |
| 页帧编解码 | [bigint_page.cpp](../src/protocol/bigint_page.cpp) 和 [result_http.hpp](../src/protocol/result_http.hpp) |
