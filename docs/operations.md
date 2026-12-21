# XDuckDB 部署与运维

本指南覆盖 Trino 484 只读 Iceberg 集群。运行能力按[兼容矩阵](compatibility.md)中冻结的提交判定。单机 Compose 可用于上手和差分验证，跨主机与生产准入采用目标环境证据。
接口状态码和诊断头见 [HTTP 接口合同](api.md)。

## 部署准备

1. 固定 Worker commit、镜像 digest 或 binary SHA256、DuckDB gitlink、Trino 484 发行物及对应 `httpfs`。使用[容器演示](../README.md#容器演示)验证构建物。
2. 在独立 Coordinator 配置中复用仓内[协议开关](../deploy/native-iceberg/config/native.properties)及[只读访问控制](../deploy/native-iceberg/config/access-control.properties)。Java 对照使用独立集群，两组读取同一组 Iceberg 快照。
3. 给 Worker 指定唯一 node ID、与 Coordinator 一致的 environment、固定 IPv4 和端口。非回环运行配置 `XDUCKDB_COORDINATOR_HOST`、`XDUCKDB_WORKER_HOST` 和 `XDUCKDB_EXCHANGE_PEERS`。最后一项包含所有允许作为生产者的 `IPv4:port`，并应随集群扩容同步更新。
4. 使用部署提供的内部共享密钥。启用 HTTPS 时给 Worker 分别注入证书、私钥和 CA 文件路径，给 Coordinator 配置内部 HTTPS 和显式 truststore。Worker 证书以实际 IPv4 SAN 校验。
5. 给每台 Worker 提供独立可写溢写目录，按容器内存、可用磁盘及并发核定预算。S3 读取身份限定到仓库前缀。Catalog 身份和 Worker 读身份分别配置，Worker 使用部署注入的只读凭据。[S3 配置](../README.md#通过-rest-catalog-规划并读取-s3-parquet)

生产配置必须同时核对 cgroup 内存上限、`XDUCKDB_DUCKDB_MEMORY_BYTES`、`XDUCKDB_DUCKDB_ALLOCATION_BYTES`、`XDUCKDB_EXCHANGE_MEMORY_BYTES`、HTTP 临时副本和线程栈。未设置 `XDUCKDB_DUCKDB_ALLOCATION_BYTES` 时只使用 DuckDB `memory_limit` 和溢写额度；设置非零值会额外启用物理分配预算，显式设置为 `0` 会被启动校验拒绝，不能把两个数字相加后直接视为容器内存需求。完整变量、默认值和边界见[配置参考](configuration.md)。

注册模式进程入口如下。`<catalog-id>` 使用 Coordinator 下发到 split 的实际 Iceberg catalog ID，`<warehouse>` 是本地路径授权根。

```text
xduckdb-local-worker <worker-port> <catalog-id> <warehouse> \
  <coordinator-port> <node-id> <environment>
```

## 双节点部署与就绪检查

先用[容器演示](../README.md#容器演示)跑通本机对照。跨机验证使用独立 Trino 484 Coordinator，
关闭 Coordinator 本机调度，配置只读 Iceberg Catalog。两台 Worker 分别使用不同节点 ID 和固定 IPv4。
不要直接沿用演示网络、测试密钥或测试桶。下例假定 Linux 主机已限制入站来源，内部 HTTPS 端口为 8443。

在每台主机准备只读的 `/etc/xduckdb/worker.env`，由部署系统另行注入共享密钥和只读存储凭据。
示例使用文档地址，部署前替换为实际 IPv4，第二台的 `XDUCKDB_WORKER_HOST` 改为第二个 Peer。
证书目录只挂载本节点材料，确保 UID 65532 能读取证书和私钥、写入独占的溢写目录。

```text
XDUCKDB_COORDINATOR_HOST=192.0.2.10
XDUCKDB_WORKER_HOST=192.0.2.11
XDUCKDB_EXCHANGE_PEERS=192.0.2.11:8443,192.0.2.12:8443
XDUCKDB_TLS_CERTIFICATE=/run/xduckdb/node.pem
XDUCKDB_TLS_PRIVATE_KEY=/run/xduckdb/node.key
XDUCKDB_TLS_CA=/run/xduckdb/ca.pem
XDUCKDB_DUCKDB_SPILL_DIRECTORY=/var/lib/xduckdb/spill
XDUCKDB_DUCKDB_SPILL_BYTES=2147483648
```

按[配置参考](configuration.md)补齐存储前缀、端点和资源预算。下列命令假定启动环境已有密钥和 S3 凭据，
`IMAGE` 指向已验证的 `仓库@sha256:摘要`，`NODE_ID`、`CATALOG_ID`、`TRINO_ENV` 来自实际部署清单。
使用主机网络时每台只启动一个监听该端口的进程。预先创建独立的溢写目录并设置磁盘配额。

```sh
docker run -d --name xduckdb --network host --read-only --cap-drop ALL \
  --security-opt no-new-privileges --stop-timeout 60 --tmpfs /tmp:size=128m \
  --memory "${MEMORY_LIMIT:?}" --cpus "${CPU_LIMIT:?}" \
  --env-file /etc/xduckdb/worker.env -e XDUCKDB_TRINO_SHARED_SECRET \
  -e AWS_ACCESS_KEY_ID -e AWS_SECRET_ACCESS_KEY -e AWS_REGION -e AWS_SESSION_TOKEN \
  -v /etc/xduckdb/certs:/run/xduckdb:ro -v /srv/xduckdb/spill:/var/lib/xduckdb/spill \
  "${IMAGE:?}" 8443 "${CATALOG_ID:?}" /var/lib/xduckdb 8443 "${NODE_ID:?}" "${TRINO_ENV:?}"
curl --noproxy '*' --cacert /etc/xduckdb/certs/ca.pem --max-time 3 -fsS \
  -w '%{http_code}\n' "https://${WORKER_IP:?}:8443/readyz"
```

把 `WORKER_IP` 设为本节点通告地址。首次注册完成前允许探针失败。建议每 5 秒检查一次，
连续两次 200 再进入查询验证。503 或连接失败时暂停下一台换版。用 `/v1/info` 检查进程存活，
避免因 Coordinator 故障同时重启所有 Worker。注册约每 5 秒重试，失败后撤销就绪，成功后恢复；
若注册线程停滞，成功记录在 15 秒后失效。排空期间持续不就绪。

探针不控制 Trino 的调度。确认两台节点实际出现在 Coordinator 的
`SELECT node_id, state FROM system.runtime.nodes WHERE NOT coordinator` 结果中，再对同一快照执行扫描和分区 Join。
核对结果、跨节点交换和 Task 落点。候选池独立于 Java 池，回退时先把新查询切回 Java，
再逐台 `docker stop --time 60 xduckdb`，检查退出码和在途查询终态，保留旧镜像及配套配置。

## 上线前核对

构建候选时记录 Dockerfile、DuckDB gitlink、构建参数、镜像 ID 或仓库 digest。先用同一个镜像启动两台 Worker，核对进程实际运行的可执行文件和加载的 DuckDB 库，再跑对照和停机验证。增量构建复用的基础层也应记录身份。[镜像构建与对照入口](../README.md#容器演示)

| 核对项 | 通过条件 |
|---|---|
| 服务和路由 | Coordinator 看到预期数量的 484 节点。执行一条扫描和一条跨 Stage Join，逐个核对实际 Task 的 Worker 地址和终态。 |
| 数据 | 同一组快照下，Java 与 XDuckDB 的结果类型、行值、顺序或无序行多重集一致。回读快照 ID。 |
| 资源 | 并行查询及三类全量探针达到预定资源与延迟阈值，超限返回可归因错误，停止后结果页、Task、溢写和进程均回收。 |
| 恢复 | 在验证环境演练 Worker 掉线、排空和恢复旧镜像。记录在途查询的失败结果以及新查询的恢复证据。 |
| 孤儿 Task | 用短租约或控制面静默场景验证 `ABANDONED_TASK`、页面/连接释放和 `task_lifecycle.abandoned_tasks` 指标；确认结果页拉取不会单独续租。 |

### 跨主机验收与灰度

| 阶段 | 开始条件和留证 |
|---|---|
| 跨主机验证 | 两台 Worker 使用已固定的镜像、独立溢写目录和实际 IPv4。以同一 Iceberg 快照完成扫描和分区 Join，对照列类型和行值。核对生产者、消费者分别落在目标主机并有实际交换字节。 |
| 在途排空演练 | 用可观察的运行中查询验证停止准入、已登记 Task 的处理和进程退出码。另执行节点丢失和替换，记录在途查询的终态以及恢复后的新查询结果。 |
| 持续负载 | 固定对照数据、资源、并发和观察时长，记录成功查询吞吐、P95、进程内存峰值、Exchange 页回收和溢写空间。阈值由目标业务的 SLO 和同资源 Java 对照确定。 |
| 灰度与回退 | 用独立 Coordinator 入口按整条查询逐步放量。出现结果差异、数据 Stage 路由偏离或资源回收失败时停止新流量，按下文排空，再把新查询切回已验证的 Java 入口。 |

## 内存和溢写

配置默认值见 [Worker README](../README.md#duckdb-内存溢写和-io-配置)。配置容器上限时给线程、连接和瞬时复制留出空间。

| 核对的资源 | 当前候选的额度与观测 |
|---|---|
| DuckDB 执行与临时数据 | `XDUCKDB_DUCKDB_MEMORY_BYTES` 约束 Worker 内共享 DuckDB 受管内存。`XDUCKDB_DUCKDB_SPILL_BYTES` 和 `XDUCKDB_DUCKDB_SPILL_DIRECTORY` 约束溢写并指定目录。每台 Worker 使用独立可写卷，观察空间、峰值和退出后残留。 |
| Query/Connection 算子额度 | TaskUpdate 的 `query_max_memory_per_node` 或 Worker 默认 Query 份额会写入各 DuckDB Connection 的 `operator_memory_limit`。它能让超量排序和部分 Hash 算子按 `EXCEEDED_LOCAL_MEMORY_LIMIT` 失败并恢复连接，但各 Connection 独立计量，且不覆盖所有 DuckDB 分配，不能替代 cgroup 硬上限。 |
| Exchange Page | `XDUCKDB_EXCHANGE_MEMORY_BYTES` 管节点 Page 池，`XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES` 管该节点上单个 Query 的份额。认证的 `/v1/memory` 返回池容量、保留值及 Query/Task 归属。 |
| 进程总占用 | 从 cgroup 或进程读取内存和峰值。页预算与 DuckDB 预算之外还有 HTTP 临时副本、线程栈和运行库开销。 |

`/v1/memory` 的 `pool.maxBytes` 和 `reservedBytes` 描述 Exchange Page 池，`queryMemoryReservations` 与 `taskMemoryReservations` 按同一时刻的 Task 页保留汇总。它不是 DuckDB Buffer Manager 的完整内存视图，也不包含 HTTP 临时副本、线程栈和运行库开销。排障时先确认 Worker 制品和指标版本，再比较同一时刻的 Exchange 保留、DuckDB 池用量、RSS、cgroup 和磁盘数据。[内存响应与记账](../src/server/local_worker.cpp)

## 排障

取证至少记录 QueryId、首次失败的 Stage/Task、相关 producer Task、Worker 版本和时间窗。对照 QueryInfo 的最终错误、Task 状态和对应节点，保留有界摘要。

| 现象 | 核对顺序 |
|---|---|
| 未注册或未调度 | 查 Worker 进程和 `/v1/info`，再核对 Coordinator 端口、environment、node ID、内部认证和 TLS 证书。注册成功后再查实际 Task 路由。 |
| TPC-H Runner 报 Java Worker membership 超时 | 先看异常中的 `last_observed` 和 `last_query_error`，再看输出目录 `java-coordinator`、`java-a`、`java-b` 的 `data/var/log/server.log` 与 `launcher.log`。默认等待 120 秒；高负载 Runner 可用 `--java-node-ready-timeout-seconds` 调整。成员长期缺失通常是 JVM 启动失败、端口冲突或注册配置错误，不应继续按 DuckWorker 结果错误排查。 |
| 首包 TaskUpdate 返回 `400` | 核对 JSON、Task ID、输出缓冲、凭据、增量更新冲突、Coordinator 版本、split 类型、输出布局和连接器配置。这些请求合同错误保持同步 `400`。[源码定位与回放](../CONTRIBUTING.md#用-taskupdate-定位拒绝原因) |
| Task 快速 `FAILED` 且错误为 `REMOTE_TASK_ERROR` | 查 `TaskStatus.failures[0]` 的具体类型。`XDuckDBUnsupportedFragment` 表示 Fragment 已识别但当前算子、函数或 frame 语义未实现，例如 `lag()` 或带偏移窗口。注册模式返回 `200 TaskInfo` 和稳定失败终态，不是首包 `400`。`XDuckDBUpstreamTaskFailure` 表示下游已采信匹配的上游 `REMOTE_TASK_ERROR`，应沿首个失败 Task 继续定位。 |
| `503` 持续增加 | 读取 `X-XDuckDB-Unavailable-Reason` 及认证端点 `/v1/xduckdb/metrics`。按活跃 Task 上限、终态记录上限、未登记、锁等待、预留实例上限、停机或可恢复 Split 积压分类。计数在进程重启时清零。 |
| `413 split_queue_batch_too_large` 或 `413 split_queue_tracked_limit` | 这两类是不可用同包重试恢复的容量拒绝。检查 `task_http_413`、Coordinator 批次大小、`XDUCKDB_MAX_PENDING_SPLITS_PER_TASK`、tracked Split/字节上限和单 Split 元数据大小；需要上游拆批、提高 Worker 额度或结束当前 Task。 |
| Task 突然 `FAILED` 且错误为 `ABANDONED_TASK` | 表示 Worker 在 `XDUCKDB_TASK_CONTROL_LEASE_TIMEOUT_SECONDS` 内没有收到 Coordinator 控制面访问。检查 Coordinator 到 Worker 的状态轮询、网络分区、Worker 负载和 GC/线程阻塞；结果页持续读取不会刷新该租约。超时后 Task 资源已释放，终态仍保留 5 分钟。 |
| 结果 GET 持续 `204` | 查看 `X-Trino-Buffer-Complete`、`X-Trino-Task-Failed`、实例与 token。未完成空页维持原 token。结合同一窗口内上游 Task 的扫描、聚合、输出背压和消费者取页进度定位。 |
| `PAGE_TRANSPORT_TIMEOUT` | 核对首次报错 Task、最后失败的操作及 producer 的实例状态。该超时记录连续传输失败，正常的未完成空页会重置计时。 |
| 算子内存或磁盘不足 | 同时查看进程内存、磁盘水位、DuckDB 临时目录和异常原因。修改资源参数前固定查询、快照、并发和 spill 目录，重复同一输入确认触发边界。 |
| Compose 的 Java 对照建表超时 | 从异常中取得 QueryId，核对 `CREATE TABLE` 是否仍在等待 Iceberg 元数据的 S3 `PutObject`，再检查 SeaweedFS 的 `failed to find writable volumes` 及 `/data` 实际可用空间。确认可写卷后启动新演示项目，原查询和镜像可直接复用。 |
| Compose Runner 在构建、启动、等待或查询阶段失败 | 先读输出目录的 `run.log` 确认完整 Runner 输出。CI 管道会对 Runner 和 Compose 输出做 JWT、CI 环境敏感值和 Runner 当次生成密钥的脱敏；Runner 在任何 Compose 输出前通过一次性握手把动态密钥交给外层过滤器，握手本身替换为脱敏标记。再读 `diagnostics/failure.json` 的失败阶段、异常类型和错误信息，并用 `diagnostics/traceback.txt` 定位调用栈。`compose-ps.txt`、`compose-images.txt` 和 `compose-logs.log` 用于核对容器、镜像与服务日志，`docker-info.txt` 用于核对 Docker Engine 状态。CI 会上传脱敏后的 `run.log` 和整个 `diagnostics/` 目录；诊断写入或单条命令失败只记录错误，不覆盖原始业务异常。 |

### CI Artifact 路径脱敏合同

四个上传 Artifact 的 Job 都在 `actions/upload-artifact` 前执行 `tests/artifact_redaction.py`。该工具递归处理日志、JSON、JSONL、YAML 和 properties 等文本证据，把 GitHub Runner、Windows 用户目录和显式工作区赋值统一替换为 `<WORKSPACE>` 或 `<CI_*>` 占位符。它只改写待上传的证据副本，不影响测试运行中的原始日志、查询语义比较和本地诊断。

主测试 Job 分别覆盖 `ci-iceberg-jdbc`、`ci-iceberg-s3`、`ci-tpch-tiny` 和 `ci-tpch-sf1-rest`；Native Compose、Final Image Supply Chain 和 Java Reference 分别覆盖自己的输出目录。每个新 Artifact 都包含 `artifact-redaction.json`，记录扫描文件数、变更文件数、字节数和错误类别。报告中的扫描根路径也经过同一套环境路径和个人目录规则脱敏，避免审计 JSON 自身回传 Runner workspace。Final Image 的 `SHA256SUMS` 继续只覆盖既有合同成员，不把脱敏报告自身加入总清单；路径脱敏后会重建总清单以及 runtime SBOM、owner binding、license sources、license enrichment 和 license content 五类 sidecar，使校验和绑定实际上传字节。

历史 Run235 Iceberg Artifact 仍保留 42 个公开 Runner 路径命中；历史 ZIP 不可改写，该结果只绑定 Run235。新提交产生的 Run 必须重新下载 Artifact 并复算隐私，新 Artifact 的 `home_path` 与 `public_runner_paths` 都应为 0。

### Native Compose 日志脱敏合同

`run_demo.py` 每次运行都会生成三个仅存在于本次 Compose 项目的密钥，即 `XDUCKDB_TRINO_SHARED_SECRET`、SeaweedFS reader secret 和 writer secret。它们不来自 CI 静态环境，因此普通环境变量名扫描无法让外层 `--redact-stream` 提前知道这些值。

CI 的 native-compose Step 显式设置 `XDUCKDB_REDACTION_HANDSHAKE=1`。Runner 在 Compose 构建和子进程输出前向 stderr 输出一次 base64 握手，外层过滤器解析握手后按长度降序替换三个动态密钥，并把握手行本身写成 `[REDACTED_REDACTION_HANDSHAKE]`。`failure.json`、`traceback.txt`、`compose-logs.log` 等诊断文件由 Runner 直接写入，因此 `collect_failure_diagnostics()` 还会显式接收同一组运行时密钥，不依赖密钥名匹配。

直接执行 `run_demo.py` 时不设置握手开关，也不会向终端打印编码后的密钥集合。若需要把本地输出交给其他日志系统，应自行通过 `--redact-stream` 管道或受控重定向处理；脱敏过滤器不保证覆盖未经该管道的原始输出。

## 排空与回退

停止向候选集群发送新查询，再向 Worker 发送 `SIGTERM` 或 `SIGINT`。Worker 在 `/v1/info` 报 `SHUTTING_DOWN`，拒绝新 Task，继续处理已登记 Task 的更新和取页。默认排空 30 秒、状态观察 12 秒，HTTP 与算子清理另有 10 秒上限。Compose 默认停止宽限 60 秒。修改 Worker 停机参数时按三段时间预留容器宽限。

观察 Coordinator 已识别节点停机，核对在途 Query 终态、Worker 退出码和溢写回收。退出码 `1` 需要保留现场并查实际停机阶段。在途 Task 不能移到替代 Worker 接续。回退时恢复已验证的独立 Java 集群或上一套 Worker 镜像和配置，用相同快照重新发起查询，复核行集、路由、资源和错误率。

### 逐台替换 Worker

1. 固定旧版与候选制品，确认其能接收同一个 Coordinator 版本的任务并互读 Direct Exchange Page。核对剩余节点能承担排空窗口内的查询。
2. 给一台 Worker 发送 `SIGTERM`。查 `/v1/info` 的 `SHUTTING_DOWN`，再从 Coordinator 的 `system.runtime.nodes` 确认节点进入 `shutting_down`。两次检查之间仍可能有调度请求抵达该节点。
3. 核对已登记的在途 Task 是否完成。等待旧进程退出 `0` 并释放端口，再用原节点 ID 和地址启动替代进程。
4. 确认替代进程已注册且实际运行候选制品。执行一条会产生多个数据 Task 的跨 Stage 查询，核对结果和新旧节点的 Task 落点。混部验证通过后再替换下一台。退出异常、查询结果偏差或 Task 路由偏离时暂停替换。

#### 在本机复现排空

在 Linux 上使用 JDK 25、原版 Trino 484 发行包和源码、SeaweedFS 4.57、DuckDB 对应的 `httpfs` 及两个 Worker 二进制。将实际加载的同一份 `libduckdb.so` 放在两个二进制都能找到的路径。命令在 XDuckDB 仓库根目录执行，输出目录使用本轮尚未创建的路径。

```sh
python3 deploy/java-reference/verify_worker_rollout.py \
  --trino-server /path/to/trino-server-484 \
  --trino-source /path/to/trino \
  --old-worker /path/to/previous/xduckdb-local-worker \
  --worker build/release/xduckdb-local-worker \
  --duckdb-library-sha256 "$(sha256sum /path/to/libduckdb.so | cut -d ' ' -f 1)" \
  --seaweedfs /path/to/weed \
  --httpfs /path/to/httpfs.duckdb_extension \
  --source-schema tiny \
  --output-dir test/localrun/worker-rollout
```

Runner 自建两个 Coordinator 和 Iceberg 测试快照。两轮排空分别使用独立的 `lineitem` 副本，确保目标节点会读到新的 Parquet 文件。每轮暂缓待替换节点的一个 Parquet GET，核对已登记的扫描 Task 在 Coordinator 观察到 `shutting_down` 后仍是原 `RUNNING` 实例。新 Q6 在剩余节点完成后释放读取，校验在途 Q6 的结果和终态，再替换进程。`identity.json` 记录制品，`fixture.json` 和 `drain-fixture.json` 记录快照，`timeline.jsonl` 记录按 QueryId 关联的状态。全部检查及清理通过后写出 `result.json`。演练使用单宿主机回环 HTTP。

演练回退时，交换 `--old-worker` 与 `--worker`，并使用一个新的 `--output-dir`。回读混部和双节点恢复后的查询结果及执行制品。任一阶段失败时保留该轮输出，用时间线最后一个事件定位发生在 Task 观测、节点摘除、对账还是退出阶段。

#### 在 Compose 中复现换版与回退

在运行 Docker Engine 的 Linux 主机执行。先按 [容器构建说明](../README.md#容器演示) 准备两版 Worker 镜像和 Compose YAML 固定的 Trino 484、SeaweedFS 镜像，并核对它们在本地的镜像 ID。Runner 使用测试网段 `172.29.84.0/24`，宿主机需能直连该 bridge，且同一网段只有一个演练项目。SeaweedFS 数据放在演练专用的 2 GiB tmpfs。

```sh
python3 deploy/native-iceberg/verify_compose_rollout.py \
  --trino-source /path/to/trino \
  --old-image xduckdb:previous \
  --image xduckdb:candidate \
  --duckdb-library-sha256 "$DUCKDB_LIBRARY_SHA256" \
  --output-dir test/localrun/compose-rollout
```

Runner 逐台调用 Compose `stop`，确认退出码后，用保留原节点 ID 和地址的服务重建容器。启动时及最后一次查询后核对实际镜像、可执行文件和加载的 DuckDB 库。依赖镜像已在离线环境按原版 ID 导入时，可以用 `--trino-image` 和 `--seaweedfs-image` 指定本地名称。回退时交换 `--old-image` 和 `--image`，另用新的输出目录。演练成功后自动清理项目容器、网络和卷。

本地进程对照在所有查询检查通过后还要核对 Worker 的退出码。正常收尾要求退出 `0`。掉线用例会登记实际收到 `SIGKILL` 的原 Worker，替代 Worker 仍需正常退出。若 Runner 报某台 Worker 退出异常，应按本次运行的进程、Query 和末次 Task 状态排查。[进程管理](../deploy/java-reference/verify_native_scan.py)

TPC-H 对照结束时，从 `snapshot-readback.json` 核对逐表快照和读回 QueryId，从进程退出码核对本轮收尾。SeaweedFS 测试进程收到 `SIGTERM` 后有 120 秒完成客户端、HTTP 和 gRPC 的关闭。逾期由 Runner 强制回收，再等待至多 5 秒，并将本轮记为失败。若查询已失败，Runner 在 stderr 记录存储清理异常并保留查询异常。[存储清理代码](../deploy/java-reference/run_local_iceberg.py)

单机演示的 Compose 清理时限是 90 秒。清理失败时，Runner 在 stderr 记录 `xduckdb-demo-*` 项目名与清理异常类型。查询同时失败时，原始查询异常继续传给调用者。查询通过但清理失败时，Runner 仍以失败退出。

使用输出里的项目名和本次使用的 Compose 文件重试 `down --volumes`。如果 Runner 已删除临时凭据和 S3 配置，可用占位值满足变量插值。最后按 `com.docker.compose.project` 标签确认容器、网络和卷归零。此操作适用于本次演示自产且可重建的数据卷。[Compose 收尾](../deploy/native-iceberg/run_demo.py)
