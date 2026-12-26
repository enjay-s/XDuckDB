# DuckWorker 配置参考

本文按当前 `src/server/main.cpp` 的启动解析记录环境变量、默认值和硬边界。命令行位置参数仍以进程用法为准，部署文档中的资源核算见[部署与运维](operations.md)，HTTP 合同见 [API 参考](api.md)。

## 命令行

本地回放模式：

```text
xduckdb-local-worker <port or 0> <Iceberg catalog ID> <warehouse>
```

注册模式：

```text
xduckdb-local-worker <port or 0> <Iceberg catalog ID> <warehouse> \
  <coordinator port> <node ID> <environment>
```

参数数量必须是 4 或 7。端口 `0` 表示由操作系统分配监听端口，随后 Worker 可通过注册流程通告实际端口。注册模式下，非回环 `XDUCKDB_WORKER_HOST` 要求固定端口且必须配置 `XDUCKDB_EXCHANGE_PEERS`。

## 节点、认证和传输

| 环境变量 | 默认值 | 边界和语义 |
|---|---|---|
| `XDUCKDB_TRINO_SHARED_SECRET` | 空 | 注册模式必需。用于 Trino 484 内部 JWT 的 HKDF-SHA256 派生；长度不超过 4096。 |
| `XDUCKDB_COORDINATOR_HOST` | `127.0.0.1` | 必须是数字 IPv4；当前启动校验使用 `inet_pton`，不解析 DNS 主机名。 |
| `XDUCKDB_WORKER_HOST` | `127.0.0.1` | 必须是数字 IPv4；非回环时要求固定端口和 Exchange 白名单。 |
| `XDUCKDB_EXCHANGE_PEERS` | 空 | 逗号分隔的 `IPv4:port` 白名单，总长度不超过 4096。为空时只允许回环生产者。 |
| `XDUCKDB_TLS_CERTIFICATE` | 空 | PEM 服务证书路径，必须是常规文件。 |
| `XDUCKDB_TLS_PRIVATE_KEY` | 空 | PEM 私钥路径，必须是常规文件。 |
| `XDUCKDB_TLS_CA` | 空 | 受信 CA PEM 路径，必须是常规文件。 |

TLS 三项必须同时为空或同时非空。启用后入站服务使用证书和私钥，出站注册与 Direct Exchange 使用 CA 校验对端。

## DuckDB、内存和溢写

| 环境变量 | 默认值 | 边界和语义 |
|---|---|---|
| `XDUCKDB_DUCKDB_MEMORY_BYTES` | `268435456` | 正整数，写入 DuckDB `memory_limit`，作为 Buffer Manager 和可驱逐缓存预算。 |
| `XDUCKDB_DUCKDB_ALLOCATION_BYTES` | 未设置时不启用 | 正整数，启用自定义物理分配记账。缺失或空字符串表示关闭；显式设置为 `0` 会被当前启动校验拒绝。 |
| `XDUCKDB_DUCKDB_SPILL_BYTES` | `2147483648` | 正整数，通过 `max_temp_directory_size` 设置溢写额度。 |
| `XDUCKDB_DUCKDB_SPILL_DIRECTORY` | DuckDB 默认临时目录 | 非空时必须是已存在的绝对目录。 |
| `XDUCKDB_DUCKDB_THREADS` | `2` | 1 到 64。启动时设置 DuckDB 实例共享的 `threads`，设为 `1` 可恢复原执行配置。 |
| `XDUCKDB_DUCKDB_ASYNC_THREADS` | `4` | 1 到 64。独立设置 DuckDB 的 `async_threads`。 |
| TaskUpdate `session.systemProperties.query_max_memory_per_node` | 无 Session 覆盖时使用 `XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES` | 同时作为该 Query 各 DuckDB Connection 的 `operator_memory_limit` 输入。每个 Connection 独立执行该限额，不把多个 Connection 的额度相加为 Query 总物理内存。 |

`XDUCKDB_DUCKDB_MEMORY_BYTES` 与 `XDUCKDB_DUCKDB_ALLOCATION_BYTES` 不是同一个分母。前者是 DuckDB 受管内存和驱逐阈值，后者是额外的物理分配限制。容器容量还必须覆盖 HTTP 临时副本、线程栈、运行库和 RSS。

TaskUpdate 中的 Query 内存合同先用于 Exchange Page 份额；当前实现把同一数值写入 Task 主连接、Scan/Join 子连接、Broadcast 物化连接、聚合溢写连接和排序连接的 `operator_memory_limit`。该设置只约束读取算子内存额度的排序、Hash 聚合、DISTINCT、Window 等路径，不覆盖所有 DuckDB 分配，也不能据此宣称完整 Query 物理内存硬隔离。`resource_overcommit=true` 会按既有合同提升 Page 份额，并同样映射到 Connection 算子额度。

## Exchange、Task 和 HTTP

| 环境变量 | 默认值 | 边界和语义 |
|---|---|---|
| `XDUCKDB_EXCHANGE_MEMORY_BYTES` | 等于 `XDUCKDB_DUCKDB_MEMORY_BYTES` | 正整数，节点级序列化 Page 池上限。 |
| `XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES` | 等于 Exchange 池大小 | 正整数且不得超过 Exchange 池，作为单 Query 在本节点的 Page 份额。 |
| `XDUCKDB_COMPUTE_THREADS` | `2` | 1 到 64。启动时设置推进不同 Task 的计算线程数，独立于 DuckDB 和 Exchange 线程池。 |
| `XDUCKDB_MAX_ACTIVE_TASKS` | `16` | 1 到 4096，控制活跃 Task 准入。终态记录另有最多 4096 条的注册表上限。 |
| `XDUCKDB_TASK_CONTROL_LEASE_TIMEOUT_SECONDS` | `120` | 0 到 86400。节点模式下，Coordinator 控制面请求超过该期限未访问非终态 Task 时，Worker 将其失败为 `ABANDONED_TASK` 并释放执行和页面资源。`0` 关闭孤儿回收；默认值对齐 Trino 484 `task.client-timeout`。 |
| `XDUCKDB_EXCHANGE_REQUEST_BYTES` | `65536` | 1 到 1048576，出站单次响应大小提示。实际服务端页缓冲上限为 1 MiB。 |
| `XDUCKDB_HASH_OUTPUT_BUFFER_BYTES` | `1048576` | 1048576 到 16777216，HASH 输出页缓冲相关额度。 |
| `XDUCKDB_MAX_PENDING_SPLITS_PER_TASK` | `100000` | 0 到 1000000。限制单个 Task 的 `work_` 待执行 split 数量；弹出后释放名额。当前积压导致的拥塞返回 503，单批超过空队列上限返回 413。 |
| `XDUCKDB_MAX_TRACKED_SPLITS_PER_TASK` | `1000000` | 0 到 10000000。限制 `seen` 为幂等重放保留的累计唯一 split 指纹数量；弹出不释放该额度，超限返回 413。 |
| `XDUCKDB_MAX_PENDING_SPLIT_METADATA_BYTES` | `67108864` | 0 到 `INT64_MAX`。限制待执行 split 元数据的保守估算字节，不等同 Parquet 数据或 DuckDB 扫描内存；积压拥塞返回 503，单批超过空队列上限返回 413。 |
| `XDUCKDB_MAX_TRACKED_SPLIT_METADATA_BYTES` | `268435456` | 0 到 `INT64_MAX`。限制幂等去重保留的累计 SHA-256 指纹和哈希表项估算字节，超限返回 413。 |

HTTP 线程池固定 8 个线程。等待处理的连接数上限取 `XDUCKDB_MAX_ACTIVE_TASKS` 的两倍，最少 32，最多 256，默认 32。队列满时直接断开新连接，节点探测也可能受影响。最多 4 个请求可进入阻塞等待，POST 更新额外保留 1 个等待名额。请求体上限为 1 MiB，读写超时为 5 秒，keep-alive 最大复用次数为 1。

## 停机

| 环境变量 | 默认值 | 边界和语义 |
|---|---|---|
| `XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS` | `30` | 1 到 3600，等待已登记 Task 排空的主期限。 |
| `XDUCKDB_SHUTDOWN_GRACE_SECONDS` | `12` | 1 到 3600，排空后的状态观察宽限。 |

进程捕获 `SIGTERM` 和 `SIGINT`。HTTP/算子清理还有内部 10 秒上限，容器停止宽限应覆盖排空、观察和清理三段时间。

## Compose 编排变量

下面两个变量由 [`deploy/native-iceberg/compose.yaml`](../deploy/native-iceberg/compose.yaml) 或 Runner 消费，不是 `xduckdb-local-worker` 进程在 `main.cpp` 中直接解析的配置。

| 环境变量 | 默认值 | 边界和语义 |
|---|---|---|
| `XDUCKDB_WORKER_IMAGE` | `xduckdb:trino-484` | Compose 使用的 Worker 镜像 tag 或 digest；默认设置 `pull_policy: never`，本地镜像必须先构建或由 Runner 载入。 |
| `XDUCKDB_STOP_GRACE_PERIOD` | `60s` | Docker Compose 发给 Worker `SIGTERM` 后等待退出的宽限时间，使用 Compose/Docker duration 格式。它必须覆盖 Worker 的排空主期限、状态观察宽限和内部清理上限。 |

`XDUCKDB_NATIVE_PORT` 和 `XDUCKDB_JAVA_PORT` 同样是 Compose 主机端口映射变量，分别映射到本地 Coordinator 和 Java Reference 端口，不进入 Worker 进程配置。

Compose 演示还使用以下夹具变量。它们由 `deploy/native-iceberg/compose.yaml`、`deploy/native-iceberg/run_demo.py` 或 Java Reference Runner 消费，只存在于隔离测试网络和本地演示环境。

| 环境变量 | 消费者 | 边界和语义 |
|---|---|---|
| `XDUCKDB_FIXTURE_WRITE_SECRET` | SeaweedFS 写入凭据和 Trino Catalog 配置 | 必填；通过 `XDUCKDB_CATALOG_SECRET` 注入 Coordinator 的 Iceberg 配置，不写入镜像或文档默认值。 |
| `XDUCKDB_FIXTURE_READ_SECRET` | Native Worker 的 `AWS_SECRET_ACCESS_KEY` | 必填；只授予测试桶读取权限，Runner 会把它加入日志脱敏集合。 |
| `XDUCKDB_FIXTURE_S3_CONFIG` | SeaweedFS S3 配置文件挂载路径 | 必填；指向由 Runner 生成的只读 JSON 配置，包含夹具访问身份和桶映射。 |
| `XDUCKDB_CATALOG_SECRET` | Compose 中的 Trino Coordinator | 由 `XDUCKDB_FIXTURE_WRITE_SECRET` 插值得到，供 `iceberg.properties` 的 `${ENV:...}` 解析。 |

## 执行开关

布尔变量只接受未设置/空、`false` 或 `true`；其他值会导致启动失败。

| 环境变量 | 默认值 | 语义 |
|---|---|---|
| `XDUCKDB_SCAN_AGGREGATION` | `false` | 将受支持的扫描、过滤、投影和 PARTIAL 聚合放入 DuckDB pipeline。 |
| `XDUCKDB_FINAL_AGGREGATION` | `false` | 将受支持的 RemoteSource 和 FINAL 聚合放入 DuckDB pipeline。 |
| `XDUCKDB_JOIN_PIPELINE` | `false` | 将受支持的等值 Join 链绑定为单条 DuckDB 查询。 |
| `XDUCKDB_EXCHANGE_PREFETCH` | `false` | 为无序分区 Join 提前读取一个有界远端响应，开启后另有 2 个预取线程。 |

这些开关只改变执行实现，不改变 Trino 计划合同、结果语义或路由要求。

## S3/REST Catalog

启用 `XDUCKDB_S3_PREFIX` 后，启动时会加载本地签名 `XDUCKDB_HTTPFS_EXTENSION` 并创建 DuckDB S3 secret。

| 环境变量 | 要求 |
|---|---|
| `XDUCKDB_S3_PREFIX` | 必须是 `s3://bucket/prefix/` 形态。 |
| `XDUCKDB_HTTPFS_EXTENSION` | 必须是存在的绝对路径扩展文件。 |
| `XDUCKDB_S3_ENDPOINT` | 仅允许主机和端口字符。 |
| `AWS_ACCESS_KEY_ID`、`AWS_SECRET_ACCESS_KEY`、`AWS_REGION` | S3 初始化必需。 |
| `AWS_SESSION_TOKEN` | 可选，临时凭据时提供。 |
| `XDUCKDB_S3_USE_SSL` | 空、`true` 或 `false`。 |

凭据只从部署环境或受控 secret 注入，不写入仓内配置、日志或文档。

## 测试、夹具和诊断变量

以下变量只服务于 `deploy/java-reference/`、`deploy/native-iceberg/` 和测试诊断脚本，不是生产 Worker 的启动配置。生产部署应使用云凭据、secret manager 或受控挂载，不应复用这些夹具变量。

| 环境变量 | 消费者 | 边界和语义 |
|---|---|---|
| `XDUCKDB_CATALOG_ACCESS_KEY` | `run_local_iceberg.py` 生成 Trino Catalog 配置 | Java Reference 写入身份；与 `XDUCKDB_CATALOG_SECRET_KEY` 成对使用，只进入临时 Catalog 配置。 |
| `XDUCKDB_CATALOG_SECRET_KEY` | `run_local_iceberg.py` 生成 Trino Catalog 配置 | Java Reference 写入密钥；不得提交到日志或长期证据。 |
| `XDUCKDB_FIXTURE_CA` | Java/网络 Runner 和 TLS 负向测试 | 指向临时生成的测试 CA PEM，用于验证 HTTPS 成功路径和不可信证书拒绝路径。 |
| `XDUCKDB_FIXTURE_STREAM_SECRET` | 脱敏合同测试 | 仅用于构造动态日志密钥，验证流式脱敏器按运行时密钥替换输出。 |
| `XDUCKDB_REDACTION_HANDSHAKE` | `run_demo.py` 和 CI 日志过滤器 | 设为 `1` 时输出一次 base64 握手；握手不是加密，只用于同一 CI 管道内识别后续动态密钥。 |

## 启动失败语义

配置解析失败会向 stderr 输出具体变量或参数错误并返回非零退出码。端口绑定失败返回 `1`。配置通过后 DuckDB 打开、扩展加载或 S3 secret 初始化失败也会在启动阶段退出，不会以半初始化状态注册到 Coordinator。
