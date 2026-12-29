# XDuckDB · 面向 Iceberg 的原生 Trino Worker

XDuckDB 的目标是在原版 Trino Coordinator 下运行独立的 C++ Worker。Trino 负责 SQL、Catalog、Iceberg 快照和 Task 编排，Worker 嵌入 DuckDB 执行分配给自己的计划与文件范围。

| 读者 | 入口 |
|---|---|
| 初次运行 | [双 Worker 容器演示](#容器演示)、[从源码构建](#从源码构建和验证) |
| 理解架构 | [架构与执行合同](docs/architecture.md) |
| 定位 TaskUpdate 和计划解析 | [TaskUpdate 与计划解析合同](docs/plan-parsing.md) |
| 查询 HTTP 合同 | [HTTP 接口参考](docs/api.md) |
| 查询环境变量和资源边界 | [配置参考](docs/configuration.md) |
| 评估替换 | [版本、数据与协议兼容性](docs/compatibility.md) |
| 核对第三方依赖和供应链边界 | [供应链与第三方依赖审计入口](docs/supply-chain.md)、[第三方声明](THIRD_PARTY_NOTICES.md)、[SPDX 直接依赖种子清单](docs/direct-dependencies.spdx.json) |
| 部署和排障 | [启动、观测、停机与回退](docs/operations.md) |
| 开发和复现 | [源码入口、改动与回归合同](CONTRIBUTING.md) |
| 报告漏洞或了解部署安全边界 | [安全政策](SECURITY.md) |
| 协作行为与报告渠道 | [行为准则](CODE_OF_CONDUCT.md) |
| 查看全部文档 | [文档索引](docs/README.md) |

## 当前可验证范围

- 已发布能力见[兼容性矩阵](docs/compatibility.md)。本文的命令和配置随当前源码维护，运行前用 `git rev-parse HEAD` 确认版本。
- Trino 协议源码基线为公开 release [484](https://github.com/trinodb/trino/releases/tag/484)。
- 官方 [DuckDB v2.0.0](https://github.com/duckdb/duckdb/releases/tag/v2.0.0) 作为 `third_party/duckdb` 子模块固定到 `d54cbbe3df17e8e5ce68312f483b4155836112aa`。
- C++ 组件解析 484 的 Iceberg v2 Parquet split，按字段 ID 和 split 半开区间读取最多 16 列。当前发布合同支持 INTEGER、BIGINT、VARCHAR、DATE、DECIMAL 和 BOOLEAN 物理列，覆盖投影、NULL 过滤、分组和 HASH 交换。BIGINT/VARCHAR 已覆盖 identity 分区、可空字段演进和适用的 Parquet 位置删除。[兼容矩阵](docs/compatibility.md)
- 未压缩、未加密的 Trino Page 提供 Java 序列化器字节对照，覆盖多类型列、NULL、复合 HASH 和 DECIMAL 聚合中间状态。
- 单 Fragment 的 Iceberg 扫描支持增量 split、按页拉取、应答和背压。两份原版 Coordinator 生成的扫描任务已经过本机 HTTP 回放，与 Java Worker 对账。
- 原版 Coordinator 已直接调度两个 C++ 进程。TPC-H 覆盖扫描过滤、部分及最终聚合、分区及广播 Join、去重、TopN 和有序归并。DuckDB 执行本地扫描、Join 和外部排序，也为高基数分组提供临时表和排序。Worker 通过 HTTP 或 HTTPS 直接交换 Trino Page。跨物理主机、更多类型和 HDFS 待验收。
- 当分布式计划给每个 Window Task 分配完整分区时，DuckDB 按 Trino 计划的排序和 NULL 规则执行 `row_number()`、`rank()` 和 `dense_rank()`。当前实现还支持 Trino 为 `INTERSECT ALL` 和 `EXCEPT ALL` 生成的多输入窗口计划，合并 RemoteSource 后对分路标记做整分区计数，再按计划谓词保留正确的行数。
- 普通无序 `LIMIT` 覆盖 Iceberg 扫描、过滤后扫描和经 GATHER 汇总的最终 Fragment。达到行数后，扫描 Task 停止读取剩余 split，最终 Task 发布结果并开始排空，由 Coordinator 取消仍在运行的上游 Stage。

## 从源码构建和验证

构建 Worker 需要 C++17 工具链、CMake、Ninja、GNU `patch` 和 OpenSSL 1.1.1 或 3.x 开发库。测试需要 Python 3。
CMake 校验固定 DuckDB 版本的源文件，在构建目录应用分配记账补丁。DuckDB 子模块继续跟踪官方源码。

```sh
git submodule update --init --recursive
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
CMAKE_BUILD_PARALLEL_LEVEL=2 cmake --build build/release --parallel 2
ctest --test-dir build/release --output-on-failure --parallel 1
```

提交前可运行不依赖 C++ 构建产物的文档与合同 Gate：

```sh
python3 -m unittest discover -s tests -p '*_test.py'
python3 -m unittest tests.configuration_contract_audit_test
python3 tests/configuration_contract_audit.py
python3 tests/contract_comment_audit.py
python3 tests/header_contract_audit.py
python3 tests/docs_contract_audit.py
python3 tests/doc_freshness_audit.py
python3 tests/workflow_command_audit.py
```

测试用固定 DuckDB 版本在本地生成包含字段 ID 和多个行组的真实 Parquet 文件，并检查相邻 split 合并后是否漏行、重读或丢失 NULL。HTTP 用例生成一百万行验证增量消费和结果回收。

构建版 Worker 动态加载 `libduckdb.so`。运行环境使用与构建工具链匹配的 C++ 运行时。遇到 `GLIBCXX_* not found` 或 `CXXABI_* not found`，先用 `ldd build/release/xduckdb-local-worker` 核对实际解析到的 `libstdc++` 和 DuckDB 库，再使用匹配的运行时或仓内容器。
`duckdb_buffer_allocator` 验证拒绝分配和扩容后的余额、原缓冲内容及缩容释放。

用公开 Trino 484 的 server `lib/` 和 Java 25 验证 Page 兼容性：

```sh
bash tests/page-oracle.sh /path/to/trino-server-484/lib \
  build/release/iceberg_split_test test/localrun/page-oracle
```

GitHub Actions 的 Worker job 在同一次 Release 构建上运行组件测试、Java Page 字节对照、JDBC Iceberg 差分、隔离网络的 REST/S3 HTTPS 与掉线恢复，以及 TPC-H。SF1 额外核对指定 Fragment 的 DuckDB 执行路径、四并发查询、限额拒绝和页余额回收。Compose job 使用公开 Dockerfile 构建双 Worker 镜像，并运行布尔列差分、SF1 和排空验证。工作流固定公开依赖并上传快照、查询结果、路由与制品校验和。[CI 工作流](.github/workflows/build.yml)

## 两个公开仓库

- [XDuckDB](https://github.com/enjay-s/XDuckDB) 存放 Worker 实现、测试和构建入口。
- [Trino](https://github.com/enjay-s/trino) 用于跟踪公开 Trino 基线与需要独立评审的兼容工作。上游为 [trinodb/trino](https://github.com/trinodb/trino)。

## 原版 Trino 的 Iceberg 对照入口

### 容器演示

部署到独立节点时请先看[双节点部署与就绪检查](docs/operations.md#双节点部署与就绪检查)。
注册模式提供 `GET /readyz`，供编排系统识别注册失败、失联和排空。

Linux x86-64 安装 Docker Compose v2 并初始化 DuckDB 子模块后，可从源码构建 Worker 镜像并验证两台 C++ Worker 的 S3 读取和 Direct Exchange。

```sh
git submodule update --init --recursive
python3 deploy/native-iceberg/run_demo.py \
  --output-dir test/localrun/native-iceberg-demo --build-jobs 2
```

脚本启动原版 Trino 484 Coordinator、两个 XDuckDB、SeaweedFS 4.57 和一个用于生成数据及对照 SQL 的独立 Java Trino。Worker 使用测试桶的只读凭据，Native Coordinator 使用 Trino 的只读访问控制。两个 SQL 入口只发布到回环地址，内部节点通信使用隔离容器网络内的 HTTP。实验网络使用 `172.29.84.0/24`，需要确保该网段可用。`result.json` 保存镜像身份、固定快照、源对象、Task 地址、交换量和行集。`iceberg_boolean` 记录五条查询的三值逻辑、分组结果、实际 BOOLEAN HASH 路由和收页证据。脚本退出时回收本次 Compose 项目的容器和样本卷。

验证从源码重建的发布候选时，可以先用公开 Dockerfile 禁用旧构建层，再用原镜像跑双 Worker SF1 对照。`/path/to/trino` 需要包含公开的 Trino 484 源码提交。

```sh
docker build --no-cache --build-arg BUILD_JOBS=2 --tag xduckdb:trino-484-candidate .
XDUCKDB_WORKER_IMAGE=xduckdb:trino-484-candidate \
  python3 deploy/native-iceberg/run_demo.py --skip-build \
  --trino-source /path/to/trino --source-schema sf1 \
  --output-dir test/localrun/native-iceberg-candidate
```

`worker-runtime.json` 记录两台 Worker 的镜像 ID、进程可执行文件和已加载 DuckDB 库的 SHA256。Runner 在查询前后核对这些值。`result.json` 同时保留查询结果与停机结果。镜像的基础发行版和 `httpfs` 校验和由 Dockerfile 固定，Ubuntu 包仓提供构建工具和运行库。[Dockerfile](Dockerfile)

在同一套 Compose 拓扑运行完整的 Iceberg TPC-H Q1–Q22：

```sh
python3 deploy/native-iceberg/run_demo.py \
  --output-dir test/localrun/native-iceberg-tpch-sf1 --build-jobs 2 \
  --trino-source /path/to/trino --source-schema sf1
```

`--trino-source` 指向含官方 484 提交的公开 Trino 源码仓库。脚本使用 Java Trino 生成八张 Iceberg v2 表，两套拓扑读取同一组快照，通过与本地进程测试相同的列类型、行值、顺序及 Native Task 路由断言。`fixture.json` 和 `cases.jsonl` 保存输入与逐条结果，`snapshot-readback.json` 保存停机前的逐表快照回执，`result.json` 绑定镜像、结果和校验和。使用 `--source-schema tiny` 可运行 SF 0.01，使用 `--skip-build` 可复用镜像。`XDUCKDB_WORKER_IMAGE` 可选择镜像 tag 或 digest。

Worker 收到 `SIGTERM` 或 `SIGINT` 后，在 `/v1/info` 报告 `SHUTTING_DOWN`。新 Task 返回 HTTP 503，已有 Task 继续更新、取页和确认。`XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS` 默认给在途 Task 30 秒排空，完成后再保留 `XDUCKDB_SHUTDOWN_GRACE_SECONDS` 指定的 12 秒，供 Coordinator 观察节点和最后的 Task 状态。HTTP 与算子清理另有 10 秒上限，排空或清理超时返回退出码 1。Compose 的 `XDUCKDB_STOP_GRACE_PERIOD` 默认 60 秒。调整前两项时，给 Compose 留出排空、状态观察与清理的总时间。

### 本地进程对照

本机完整对照使用 Java 25、公开的 [Trino 484 发行包](https://repo.maven.apache.org/maven2/io/trino/trino-server/484/trino-server-484.tar.gz) 和 [SQLite JDBC 3.51.1.0](https://repo.maven.apache.org/maven2/org/xerial/sqlite-jdbc/3.51.1.0/sqlite-jdbc-3.51.1.0.jar)。将 JDBC JAR 放入解压目录的 `plugin/iceberg/`，令 `JAVA_HOME` 指向 Java 25，然后运行。

```sh
python3 deploy/java-reference/run_local_iceberg.py \
  --trino-server /path/to/trino-server-484 \
  --worker build/release/xduckdb-local-worker \
  --output-dir test/localrun/iceberg-demo
```

脚本在尚未创建的输出目录内生成配置和 Iceberg 数据，启动两个回环 Coordinator、两个 Java Worker 和两个 Native Worker。它记录扫描、聚合、Join、排名窗口、普通 LIMIT 和集合运算的快照、结果和数据 Task，然后关闭本次启动的进程。窗口用例核对 NULL 排序、并列名次、分区和全局路由，以及 `lag()` 的显式拒绝。`lag()` 在注册模式下登记为 `XDuckDBUnsupportedFragment` Task 失败，Coordinator 顶层错误固定为 `REMOTE_TASK_ERROR` / `65542`；本地回放仍通过 HTTP `400` 暴露绑定原因。LIMIT 用例核对固定快照的行数、无序结果成员、各 Task 的输出上限和终态。集合运算核对 `UNION`、`INTERSECT`、`EXCEPT` 中的重复行和 NULL、分支内聚合、每个数据 Task 的实际落点和输出类型。Native Coordinator 启用 Trino 的 `read-only` 访问控制，脚本核对 INSERT、DELETE、ALTER TABLE 和 CREATE TABLE 返回 `PERMISSION_DENIED`，并检查快照未变化。输出中的 `native-differential.json` 记录路由与结果，`identity.json` 绑定本次 Worker 和结果文件。

加上 `--position-delete` 会由 Java Worker 在脚本生成的样本表上删除 `id=4`，检查 Iceberg 保留原有数据行并增加一份 Parquet 位置删除文件，再对照旧快照、删除后投影、过滤及 SUM。Worker 按原始数据文件路径及文件内绝对行号应用删除，每个 split 最多接受 64 个删除文件、合计 262144 条删除记录。等值删除与 v3 deletion vector 仍会显式拒绝。

加上 `--schema-evolution` 会改名 `region`，新增可空 BIGINT 和 VARCHAR 列，再追加一份新数据文件。脚本使用原版 Trino 对照旧快照和新快照，并检查过滤及 SUM。旧文件按 Iceberg 字段 ID 读取改名前的列。对于只有新文件包含的字段，Worker 根据 Coordinator 固定的 Iceberg schema 给旧文件补类型正确的 NULL。缺列补值限于无初始默认值的可空顶层字段，要求 Parquet 顶层字段 ID 完整。

JDBC 和 REST/S3 差分入口会生成两个 Parquet 文件来验证顶层 BOOLEAN 列。用例包含 `TRUE`、`FALSE`、`NULL` 的投影与过滤，以及按布尔分组后跨 Stage 合并 `count(active)` 和 `count(*)`。

加上 `--identity-partitions` 会生成包含三个分区文件的独立样本表，并对照分区列投影、等值筛选、`IS NULL` 和 SUM。Worker 按 `specId` 将 split 中的单值 Block 绑定到源字段 ID，再检查 Coordinator 下发的等值或 `IS NULL` 分区约束。当前支持顶层 BIGINT 和 VARCHAR identity 字段，其他 transform 与范围约束会拒绝。

### 运行 TPC-H Iceberg 对照

使用上面的 Trino 484 发行包、SQLite JDBC 及 Java 25。`--trino-source` 指向包含官方 484 提交的公开 Trino 源码仓库，脚本从该 Git 对象读取 Q1–Q22。

```sh
python3 deploy/java-reference/run_tpch_iceberg.py \
  --trino-server /path/to/trino-server-484 \
  --trino-source /path/to/trino \
  --worker build/release/xduckdb-local-worker \
  --output-dir test/localrun/tpch-484-tiny \
  --source-schema tiny
```

默认使用 `tpch.tiny`（SF 0.01）生成八张 Iceberg v2 Parquet 表。两个独立的原版 Coordinator 分别调度两个 Java Worker 和两个 XDuckDB。两套拓扑读取同一组快照。脚本检查列类型、行值、顺序和全部数据 Stage 的 Task 落点及终态，保存 `fixture.json`、`probes.json`、`cases.jsonl` 和 `identity.json`。`--source-schema sf1` 执行容量验证，可加 `--check-query-memory` 对照 Q9、Q21 的全局限额与 Q9、Q18、Q21 的每节点限额。该检查同时验证并发 Q6 和余额回收，结果写入 `query-memory.json`。传入 `--seaweedfs /path/to/weed --httpfs /path/to/httpfs.duckdb_extension` 可在 REST Catalog 和 S3 Parquet 上使用同一套对照。对照失败时退出码为 `1`。可用 `--query q01 --query q06` 聚焦查询，或加上 `--capture-fragments` 在私有运行目录保存实际计划。

Java Worker 成员默认等待 120 秒并要求节点集合稳定 2 秒。超时错误会包含最后观察到的节点、节点查询异常和三个 Java 节点的有界日志尾部；高负载环境可用 `--java-node-ready-timeout-seconds` 延长窗口。CI Artifact 同时保留 `java-coordinator`、`java-a`、`java-b` 的 `server.log*`、`launcher.log` 和 `object-store.log`，用于区分启动慢与 JVM 启动失败。

Runner 从 Linux `/proc` 读取两台 Worker 的可执行文件和实际加载的 DuckDB 动态库，在派发查询前检查同一拓扑内的库指纹一致。使用 `--duckdb-library-sha256` 可指定构建产物的 SHA256。实际指纹写入 `native-runtime.json`，配对测量另写入 `baseline-runtime.json`，可使用 `--baseline-duckdb-library-sha256` 固定对照库。

Runner 在关闭测试服务前把逐表快照、预期快照 ID 和读回 QueryId 写入 `snapshot-readback.json`。正常收尾后，`identity.json` 记录该文件的 SHA256。若查询结束后清理失败，退出码仍非零，已写出的快照回执和查询证据可独立复查。快照不一致时会报表名和读回 QueryId。

在途换版演练沿用原版 484 的 Q6、Java 对照和 Iceberg 数据，检查节点摘除、在途 Task 实例和新旧制品身份。[进程版排空演练](docs/operations.md#在本机复现排空) · [Compose 换版与回退](docs/operations.md#在-compose-中复现换版与回退)

在运行 Runner 或启动 Compose 前设置 `XDUCKDB_SCAN_AGGREGATION=true`，可启用 DuckDB 的扫描聚合 pipeline。Worker 根据 Fragment 绑定 Iceberg 扫描、过滤、整数或 DECIMAL 投影、分组 PARTIAL `SUM`、`AVG` 和 `COUNT`。其他 Fragment 继续使用已有的 XDuckDB 算子。设置 `XDUCKDB_SCAN_AGGREGATION=false` 可使用原有路径。进程对照可追加 `--require-scan-aggregation q01`，直接向负责扫描的 Worker 核对每个 Task 已完成的 split 数，并记录在 `cases.jsonl`。

开启扫描聚合时，普通扫描也会尝试把整组值域和过滤条件交给 DuckDB。支持直接列比较、常量 `IN` 和按字节比较的 VARCHAR。遇到无法等价绑定的表达式，整组仍由 Worker 执行。行组边界、分区值和位置删除先按 Iceberg 规则绑定，物理输入仍按选中的行组统计。

普通过滤扫描和物化广播的直接探测输入可把两个已到达的本地 split 放进同一条 DuckDB 查询。两个输入各自校验授权、字段 ID 和行组，通过 `UNION ALL` 保留重复行。只有独立扫描连接关闭插入顺序约束，让 DuckDB 并行取数。含 LIMIT、分区值、位置删除或 S3 输入时逐个读取。调度统计保留每个 split 的权重和数量。

设置 `XDUCKDB_FINAL_AGGREGATION=true` 可在无序 `RemoteSource` 上启用分组 FINAL pipeline，覆盖 DECIMAL `SUM`、`AVG` 和 `COUNT`。Worker 支持带类型保持投影的多个输入，按分支列序解码后，将 Trino Page 按批交给同一个 DuckDB 聚合，在没有输入时让出执行槽。含分支内全局 FINAL 和 PARTIAL 的计划复用 XDuckDB 的 Trino 聚合状态实现。使用 `--require-final-aggregation q01` 可核对相应 Task 的完成标记。扫描和 FINAL 都可独立开启，默认关闭。

设置 `XDUCKDB_JOIN_PIPELINE=true` 可把绑定成功的等值 Join 链放到同一条 DuckDB 查询。单路广播、分区 Exchange 和本地 Iceberg 扫描按需提供输入。一个 Fragment 有多路广播时，Worker 轮转取页，将广播数据追加到受 DuckDB 共享内存和本地溢写额度约束的临时表，读完后提交原 Join 树。这样不同消费者可以独立确认各路广播。可以用 `--require-join-pipeline q09:3 --require-join-pipeline q13:4` 对照实际 Fragment 中的 Join 数与各 Task 的完成标记。该开关默认关闭。

同时开启扫描聚合后，受支持的 Join 前后聚合也可以在同一条 DuckDB 查询中执行。开启 FINAL 聚合后，Join 的远端输入也可使用 DuckDB 按键合并 Trino 部分状态。标量广播 CROSS JOIN 在执行前等待右输入封口，并校验最多一行。`--require-join-input-aggregation q03:2 --require-join-input-aggregation q20:3` 核对指定 Fragment 的输入聚合和全部 Join。`--require-join-aggregation q19:1 --require-join-aggregation q21:2 --require-join-aggregation q21:4` 核对 Fragment 的全部聚合和 Join。Run156 Q21 Fragment 2 的真实形态是左侧 `AssignUniqueId -> Project -> FINAL` 九键归并聚合后进入 `LEFT JOIN`，右侧经本地 `GATHER` 和 `RemoteSource(REPLICATE)` 交付；Join 后是单阶段 SINGLE `bool_or`，再由外层 PARTIAL `count(*)` 汇总。residual 还会引用未进入 Join `rightOutputSymbols` 的物理列 `suppkey_38`。Run158 / `9fbaf29` 已在公开 GitHub CI 和四件 Artifact 语义复算中闭合 Run156 的 `LEFT/REPLICATED` 与 Run157 的 `RIGHT/PARTITIONED` 两个 Q21 形态，Tiny/SF1 Q21 均与 Java 结果一致；原始 TaskUpdate 逐字节回放、跨物理主机和生产数据验证仍是独立边界。该合同由 `tests/q21_fragment_contract_test.cpp` 和 `tests/iceberg_split_test.cpp` 的语义用例固定。

当本地 PARTIAL 分组键或本地列直接参与首个广播 INNER JOIN 时，Worker 可用已收齐的 BIGINT 键提前过滤。每个通道最多保留 256 个精确键。流式广播超过精确集合预算时，最多对 65,536 行使用 32 KiB 位图，排除肯定不匹配的探测行。哈希冲突、重复键和剩余谓词仍由原 Join 处理。普通过滤条件已完整绑定时，扫描只向 Join 交付投影需要的列，过滤专用列仍计入物理输入。

流式广播启动或交付新页时可先推进一次 DuckDB，没有取页进展时最多让出一个调度周期。打开文件时广播未结束、读取未完成或两个预算都超限就跳过预过滤。Exchange、分组和 Join 全部保留。

Exchange 计时里的 `duckdb_work` 记录首次打开探测侧扫描的时间 `first_probe_ns`，参与广播过滤判断的 split 数 `probe_splits`，实际使用完整键集的 split 数 `filtered_probe_splits` 和一次读取两个 split 的次数 `paired_scans`。

加上 `--baseline-worker /path/to/previous/xduckdb-local-worker`，同一轮可对比 Java、旧 XDuckDB 和当前候选。三套拓扑共享 Iceberg 快照，按轮次轮换执行顺序。`--cpus` 依次绑定 Coordinator、客户端、两台 Worker 的逻辑 CPU。`--compare-query` 选出要重复测量的查询，默认每条预热一次、测量三次。`paired.jsonl` 记录每次的 Coordinator 耗时、客户端耗时、Worker 进程 CPU、结果校验和及 Task 落点。有任何一轮未通过结果或路由检查，该查询保留原始样本并跳过性能汇总。

指定旧版 Worker 时，先完成配对预热和测量，再运行并发，避免旧版冷启动计入首批。加上 `--java-concurrency` 可给 Java Worker 重放相同的并发批次，并单独检查数据节点、结果和负载后恢复。逐请求结果见 `java-concurrent.jsonl`，批次耗时和 Worker CPU 见 `identity.json` 的 `java_concurrent`。例如 `--cpus 4 5 6 8 --worker-extra-cpus 7 9` 将 Coordinator 和客户端分别绑定到 4 和 5，三套拓扑中的 Worker A 使用 6、7，Worker B 使用 8、9。绑核限制可使用的逻辑核，不保证宿主机上其他进程不会占用这些核。

使用 `--query q09 --query q13 --query q18 --query q21 --concurrency 2 --concurrency 4 --concurrent-rounds 2` 验证并发执行。串行结果和路由通过后，Runner 从同一快照按批同时提交查询，逐条使用已保存的 Java 结果对账，并检查全部数据 Stage 的 Native Task 终态。`concurrent.jsonl` 记录逐查询结果摘要、落点及错误，`post-load.json` 检查并发后提交的新查询，`identity.json` 记录各批运行墙钟、Worker CPU 和进程生命周期 RSS 峰值。任何一条失败都会使 Runner 退出 `1`。

扩大数据规模时可用 `--source-schema sf10`，并通过 `--java-worker-heap-mib`、`--fixture-timeout-seconds` 和 `--probe-timeout-seconds` 分别设置 Java Worker 堆、造数和探针时限。`--java-spill` 为 Java 对照开启本地溢写。Q1–Q22 的查询时限为 180 秒。两个全量投影探针逐页写入运行目录的临时文件，用 GNU `sort` 保留重复行并精确对账。全排序探针按结果顺序逐字节对比。两类探针都校验列类型、快照记录数和 Native 路由，比较结束后清理临时文件。

### 验证独立网络中的 Direct Exchange

Linux 上可以用 `unshare`、`nsenter` 和 `ip` 在隔离网络中运行同一套对照。测试需要允许非特权用户命名空间，并支持 bridge 和 veth。

```sh
bash deploy/java-reference/run_network_iceberg.sh \
  --trino-server /path/to/trino-server-484 \
  --worker build/release/xduckdb-local-worker \
  --output-dir test/localrun/iceberg-network \
  --position-delete --schema-evolution --identity-partitions
```

脚本将 Native Coordinator 和两个 Worker 放入不同网络命名空间，经 veth 和桥接网络通信。报告核对各 Task 的 `self` 地址与注册端点。默认回放和本机注册使用 `127.0.0.1`。

注册模式用 `XDUCKDB_COORDINATOR_HOST` 指定 Coordinator 的数字 IPv4，用 `XDUCKDB_WORKER_HOST` 指定 Worker 的监听和通告地址。当前启动合同不解析 DNS 主机名，Coordinator、Worker 和 Exchange Peer 都必须填写数字 IPv4。非回环 Worker 需要固定监听端口和 `XDUCKDB_EXCHANGE_PEERS`，后者为逗号分隔的 `IPv4:port` 对端列表，包含当前查询可能访问的全部生产者端点。

对照命令加 `--tls` 并选择新的输出目录可验证内部 HTTPS。脚本用 `openssl` 生成临时 CA 和三个 IPv4 SAN 证书，验证 Task 端点拒绝明文连接及未认证请求，以及客户端拒绝不可信证书和错误 IP。

独立部署时同时设置 Worker 的 `XDUCKDB_TLS_CERTIFICATE`、`XDUCKDB_TLS_PRIVATE_KEY` 和 `XDUCKDB_TLS_CA`，三者分别指向服务证书、私钥和受信 CA 的 PEM 文件。Coordinator 启用 HTTPS 并配置 `internal-communication.https.required=true` 和显式 truststore。Worker 注册、Task 请求和 Direct Exchange 使用 HTTPS，证书 SAN 必须匹配实际 IPv4。内部授权继续使用 `X-Trino-Internal-Bearer`，证书用于验证服务端身份。三项变量均未提供时使用默认 HTTP。

### 运行 Java 与 XDuckDB 性能对照

Linux 上使用同一 Trino 发行包、SQLite JDBC 和 Worker 构建物。`--cpus` 顺序为 Coordinator、客户端、Worker A、Worker B，填写四个当前进程可用的逻辑 CPU。

```sh
python3 deploy/java-reference/run_iceberg_benchmark.py \
  --trino-server /path/to/trino-server-484 \
  --worker build/release/xduckdb-local-worker \
  --output-dir test/localrun/iceberg-benchmark \
  --cpus 20 21 22 23 --rows 1000000 --warmups 5 --samples 12
```

脚本生成四批 Parquet 并固定快照，交替执行两个拓扑的列比较过滤、全局 SUM、低基数和高基数分组 SUM。每组比较行集及真实 Task 落点，记录客户端耗时、Worker 进程 CPU、Exchange 字节和进程峰值 RSS。两套 Worker 使用相同 CPU 绑定，串行发起查询。结果对应共享本地文件、回环 HTTP 和预热后的样本，Java 堆与 DuckDB 内存预算分别为 1 GiB 和 256 MiB。Java 峰值 RSS 包含样本写入阶段。

脚本在查询失败时退出，并在 `cases.jsonl` 保留已经完成的用例，供区分短时性能与持续执行容量。

### 纯 Java 对照

纯 Java REST/S3 基线可独立运行。

```sh
docker compose -f deploy/java-reference/compose.yaml up -d
python3 deploy/java-reference/verify.py --output test/localrun/java-reference/result.json
```

对照入口用一个 Coordinator、两个 Java Worker、公开 Iceberg REST fixture 和 SeaweedFS 建立独立实验环境。脚本验证结果、快照、文件和 Task 落点，用于给后续 XDuckDB 端到端测试提供真实基线。实验栈的固定凭据仅用于 Compose 内部，Coordinator 只绑定本机端口。

### 回放原版 TaskUpdate

选择只有 `output → tableScan` 的单列 `BIGINT` 扫描，采用未分区、无删除文件的 Iceberg v2 本地 Parquet 表。让本机 Java Coordinator 使用以下配置，把两个 Java Worker 的端口加入捕获器放行列表。

```properties
scheduler.http-client.http-proxy=127.0.0.1:18973
internal-communication.http2.enabled=false
exchange.compression-codec=NONE
```

```sh
mkdir -p test/localrun/task-update
python3 deploy/java-reference/record_task_updates.py --port 18973 \
  --worker-port 18971 --worker-port 18972 --output test/localrun/task-update/captured.ndjson
```

运行扫描 SQL 后，用 Java 返回的 Query ID 和原始行集运行回放。仓库目录对应 Trino `local.location`。回放为每个 Task 启动一个仅监听本机的 `xduckdb-local-worker` 实例。

```sh
python3 tests/replay_trino_scan.py --worker build/release/xduckdb-local-worker \
  --warehouse "$WAREHOUSE" --requests test/localrun/task-update/captured.ndjson \
  --query-id "$QUERY_ID" --expected "$EXPECTED_ROWS_JSON" --output test/localrun/task-update/replay.json
```

### 由原版 Coordinator 派发本地 Iceberg 扫描

先用原版 Java Worker 创建同一快照内的至少两个本地 Parquet 数据文件，例如通过两次 `INSERT`。启动一个专用的原版 Trino 484 Coordinator，沿用同一个 JDBC Catalog 和文件目录。Coordinator 中启用 `discovery.type=ANNOUNCE`，关闭 Coordinator 参与数据调度、动态过滤、HTTP/2、执行重试和交换压缩。将 `XDUCKDB_TRINO_SHARED_SECRET` 设为和该测试 Coordinator 一致的共享密钥。

```sh
python3 deploy/java-reference/verify_native_scan.py \
  --worker build/release/xduckdb-local-worker --warehouse "$WAREHOUSE" \
  --environment "$TRINO_ENVIRONMENT" --coordinator-port 18974 \
  --sql 'SELECT id FROM lake.fixture.orders' \
  --expected '[[1],[2],[3],[4],[5]]' --output native-scan.json
```

脚本启动两个仅监听 `127.0.0.1` 的 C++ Worker，通过 `/v1/announce` 注册。验收要求两个 Worker 都执行 Task 且进入 `FINISHED`，SQL 的无序行多重集与 Java 基线一致。以 `SELECT sum(id) FROM lake.fixture.orders`、`--expected '[[15]]' --stages 2 --parallel-queries 2` 验证并发两阶段执行，最终 Task 必须报告读取到交换数据，且两台 Worker 都应产出部分聚合结果。

使用含跨文件重复值的表运行 `SELECT DISTINCT id`，传入 Java 基线行集及 `--stages 2 --exchange-consumers 2`，验收两个分区都读取交换页。BIGINT 局部去重每 262144 个不同键重置窗口，最终去重保留每 Task 262144 键的上限。

`deploy/java-reference/verify_projection_suite.py` 在同一快照上对照 Java 与 Native 的扫描、过滤、聚合及分区自 Join。先用 `verify.py` 创建包含两份 Parquet 文件和可空 BIGINT `id`、`amount` 的表，再运行以下命令。两个 Coordinator 使用同一 Catalog 和 warehouse。

```sh
python3 deploy/java-reference/verify_projection_suite.py \
  --worker build/release/xduckdb-local-worker --warehouse "$WAREHOUSE" \
  --environment "$TRINO_ENVIRONMENT" --coordinator-port 18974 \
  --java-endpoint http://127.0.0.1:18970 --table "$ICEBERG_TABLE" \
  --output native-projection-and-join.json
```

Join 用例设置 `join_distribution_type=PARTITIONED`，要求三个 Stage、六个 Native Task、两路生产 Stage 均传输真实结果，且无序行多重集与 Java 一致。Join 使用最多 1 MiB 逻辑载荷的 Appender 批次，将两路输入提交到 DuckDB 临时表。两路输入结束后执行本地 Join 并逐块输出。DuckDB 实例的共享内存和溢写额度约束临时表与 Join。旧的固定行数门槛已移除，分组 `SUM` 每 Task 仍最多接受 262144 个键。

可选的 `--varchar-column label` 验证 `SELECT label, id`。该路径接受直接 TableScan 的字符串输出并按字节预算切页，保留 NULL、空串和 UTF-8。单行超出输出页预算时 Task 失败。TPC-H Runner 另行覆盖 VARCHAR、DATE、INTEGER、DECIMAL 和 BOOLEAN 在实际计划中的使用。对直接扫描中的同类型 BIGINT 或 DATE 列比较，Worker 按 Iceberg 字段 ID 绑定左右列，由 DuckDB 在扫描查询中执行比较和 NULL 过滤。

每进程默认使用两个计算线程和四个远端取页线程。每个 Task 最多有一个待推进作业和一份远端结果待处理，任一时刻由一个执行者推进。每次调度最多连续推进 16 步，满 500 微秒不再启动下一步。等待输入、交接远端请求或页占用变化时立即让出。HASH Task 将 1 MiB 未确认输出页预算平分给已声明的分区，各分区独立读取、确认和关闭。HTTP 线程数为活跃 Task 上限的一半，向下取整后限制在 8～32，默认 8。Task 锁等待与长轮询共享其中除 4 个预留线程外的名额，Task 更新还可使用一个预留名额。HTTP 线程超过 8 个时，未就绪的结果页最多等待 10 毫秒，避免空分区长时间占住取页线程。默认池的结果页和所有状态长轮询仍最多等待 200 毫秒。执行锁繁忙时，已登记 Task 的状态和详情查询可返回上次发布的同版本快照。新快照发布时唤醒等待的状态请求。结果 GET 等不到锁时返回同 token 的未完成空页。Task 更新、确认和取消在用完等待额度时返回 503。结果缓冲关闭在处理完成后返回 204。每进程默认最多准入 16 个活跃 Task，登记表总上限为 4096 条。超过容量的新 TaskUpdate 返回 503。Task 结束时释放 DuckDB 连接及执行缓冲，保留状态与各分区 token。过期五分钟的终态在新任务准入时回收。先到的结果请求最多预留 128 个尚未创建的 Task 实例。

流式 Join 和远端 FINAL 聚合的无序输入由 DuckDB 按 `XDUCKDB_DUCKDB_THREADS` 和下游算子决定读取并行度。每个通道按可用页数唤醒读取者，封口时唤醒所有等待者。读取者在锁内领取页，在锁外解码和写入向量。同一通道在途远端页合计最多 65,536 行，最后一个读取者交付完毕才释放响应体。窗口计算保留单读取者。状态请求先于 Task 登记到达时，可借用共享等待名额等待最多 25 毫秒，超时仍返回 503。

DuckDB 后台线程在流式 Join、远端聚合或窗口计算中需要下一批输入时，会通知计算线程提前执行已排队的 Task。多路输入共用一次唤醒。若 DuckDB 直接产出结果或结束，没有新的输入请求，计算线程在 2 毫秒后重试。缺少 split 或预取尚未返回时，已挂起的输入不会反复触发调度。

远端结果连续 30 秒未成功应答时，Task 返回 `PAGE_TRANSPORT_TIMEOUT`，附上生产者 Task ID、缓冲区编号、token 和最后一次失败类别。正常的未完成空页会重置传输失败时间，后续仍按同一 token 读页。空页按同一生产者两次请求的起点间隔 25 毫秒限速，长轮询计入间隔。传输失败从失败时刻开始退避。

注册模式下，`GET /v1/xduckdb/metrics` 使用 Trino 内部认证，返回进程内按固定原因累计的 `task_http_503` 和 `task_http_413`。Worker 生成的 503 带 `X-XDuckDB-Unavailable-Reason`，可区分活跃 Task 上限、终态记录上限、未登记、锁等待上限、预留实例上限、停机和可恢复 Split 积压；不可恢复的单批过大或 tracked 生命周期额度返回 413。计数随进程重启清零。

认证后的 `GET /v1/task/{taskId}` 在 `X-XDuckDB-Task-Timing` 返回固定字段的 JSON。`scan_ns` 累计常规 Parquet 读取器的初始化和取块墙钟。`partition_encode_ns` 累计常规输出路径的分区及 Page 编码墙钟。`output_blocked_ns` 累计输出阻塞至下一次计算步骤或 Task 结束的时长。`fetch_ns` 累计远端取页调用的墙钟，包括该调用内的状态读回和 EOS 关闭。`fetch_attempts`、`fetch_empty`、`fetch_retries` 分别记录取页调用、正常未完成空响应和可重试响应。`input_first_ns` 和 `input_last_ns` 是首尾非空远端响应进入 Task 处理的时间，相对 Task 登记时刻，无此事件时为 `null`。终态计时在取消或完成时冻结。TPC-H Runner 的 `--capture-task-timing` 将数据 Task 的计时保存到逐条查询证据。

`--capture-exchange-timing` 额外调用认证的 `GET /v1/task/{taskId}/exchange-timing`。接口在 Task 终态返回首个可读取 Page 的时间，有固定输出分区时也返回各分区的首个 Page 时间。每个 Task 最多记录 16 个上游 `(producer Task ID, buffer)` 的首次可调度、首次请求、首次非空响应、首末批接手和 EOS 时刻，超过时设置 `inputs_truncated`。所有时间相对该 Task 登记时刻，未发生的事件为 `null`。运行中的 Task 返回 `409`。跨 Worker 对齐时使用 Task 的 UTC 登记时间并考虑节点时钟偏差。

每条输入还记录 `accepted_bytes` 和 `accepted_pages`。固定输出的 `partition_acknowledgements` 记录每分区经显式 ACK 或下一次 GET 确认释放的字节，以及首末确认时刻。两侧字节都按序列化 Page 计算，扣除 HTTP 响应中的 16 字节共用帧头。重复 token、关闭缓冲和取消丢弃的数据不增加确认量。广播和 ARBITRARY 输出的确认数组为空。

`duckdb_work` 记录流式输入的累计处理量。`peak_waiters` 是单通道同时等待输入或解码额度的 PipelineTask 数量峰值。`peak_readers` 是同时领取到页且尚未写完向量的读取者峰值，两者均不代表活跃 CPU 核数。`page_framing_ns` 统计响应帧切分和校验，`page_decode_ns` 统计序列化 Page 解码及列布局检查，`input_chunk_ns` 统计展开字节预算检查与 DataChunk 写入。`remote_pages_decoded` 是成功解码的远端页数，`input_rows` 包含经同一表函数交付的本地批次与远端行。`join_step_ns` 是流式 Join 的 `QueryPipeline::step()` 累计墙钟，包含该调用内的输入解码和 DataChunk 写入，不应与两项相加。多路广播临时表的物化不经过这些输入计数。旧 Worker 的响应可以省略整个 `duckdb_work`。

### DuckDB 内存、溢写和 I/O 配置

| 启动环境变量 | 默认值与语义 |
|---|---|
| `XDUCKDB_DUCKDB_MEMORY_BYTES` | `268435456`。进程共享的 DuckDB Buffer Manager 容量。 |
| `XDUCKDB_DUCKDB_ALLOCATION_BYTES` | 未设置或空表示不启用额外物理分配预算。大于 0 时通过自定义分配器限制 DuckDB 实际物理分配；显式设置为 `0` 会被启动校验拒绝。它与 Buffer Manager 的驱逐阈值分别计量。 |
| `XDUCKDB_EXCHANGE_MEMORY_BYTES` | 默认采用 DuckDB 内存配置的数值。限制整个 Worker 上已计入保留量的 Exchange 页，`/v1/memory` 使用该容量。与 DuckDB 算子池分别配置。 |
| `XDUCKDB_EXCHANGE_PREFETCH` | 默认 `false`。开启后，无序分区 Join 可以提前读取另一路输入。每个 Task 最多保留一份提前响应，节点有两个独立的提前取页线程。HTTP 返回前预留最多一个响应的容量，返回后按实际页字节结算。空间不足时沿用按需取页。 |
| `XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES` | 默认使用 Exchange 节点容量。限制同一 Query 在单台 Worker 上保留的 Exchange 页总量。Trino 会话的 `query_max_memory_per_node` 可以降低这个限额。`resource_overcommit=true` 允许 Query 使用整个 Exchange 节点容量。 |
| TaskUpdate Query 内存映射 | Session 的 `query_max_memory_per_node` 同时写入该 Query 各 DuckDB Connection 的 `operator_memory_limit`。每个 Connection 独立执行，约束排序和部分 Hash 算子；它不是跨 Connection 总额，也不覆盖全部 DuckDB 分配。 |
| `XDUCKDB_MAX_ACTIVE_TASKS` | `16`。单进程的活跃 Task 个数，允许 `1` 至 `4096`。Compose 可覆盖，算上等待输入和排空输出的 Task。 |
| `XDUCKDB_EXCHANGE_REQUEST_BYTES` | `65536`。一次 Direct Exchange 取页请求的目标字节数，允许 `1` 至 `1048576`。一个完整 Page 可超过该目标，响应仍受 1 MiB 页数据上限及固定协议头约束。 |
| `XDUCKDB_HASH_OUTPUT_BUFFER_BYTES` | `1048576`。每个 HASH Task 的已发布、待确认 Page 容量，允许 1–16 MiB，以字节配置，均分给分区。单页与 HTTP 响应上限沿用既有配置。按活跃 Task 数计入 Worker 进程内存预算。 |
| `XDUCKDB_DUCKDB_SPILL_BYTES` | `2147483648`。单 Worker 实例的 DuckDB 溢写文件上限。 |
| `XDUCKDB_DUCKDB_SPILL_DIRECTORY` | 本机默认使用 DuckDB 的 `.tmp`。显式设置时填写已存在且可写的绝对目录。TPC-H Runner 为每台 Worker 创建独立目录。 |
| `XDUCKDB_DUCKDB_THREADS` | `2`。同一 Worker 内的连接共享 DuckDB 执行线程池，允许 `1` 至 `64`。 |
| `XDUCKDB_COMPUTE_THREADS` | `2`。推进不同 Task 的计算线程数，允许 `1` 至 `64`。 |
| `XDUCKDB_DUCKDB_ASYNC_THREADS` | `4`。DuckDB 实例的异步 I/O 线程，允许 `1` 至 `64`。 |
| `XDUCKDB_TRINO_SHARED_SECRET` | 注册模式必填。必须与 Coordinator 的内部通信共享密钥一致；用于派生和校验 HS256 JWT。本地回放模式不使用该变量。 |
| `XDUCKDB_COORDINATOR_HOST` | 默认 `127.0.0.1`。Coordinator 的数字 IPv4；当前实现不做 DNS 解析，注册请求发送到该地址。 |
| `XDUCKDB_WORKER_HOST` | 默认 `127.0.0.1`。Worker 通告给 Coordinator 和其他 Worker 的地址。非回环地址必须固定端口并配置 `XDUCKDB_EXCHANGE_PEERS`。 |
| `XDUCKDB_TLS_CERTIFICATE`、`XDUCKDB_TLS_PRIVATE_KEY`、`XDUCKDB_TLS_CA` | 三项均为 PEM 文件路径。服务端证书和私钥用于入站 HTTPS，CA 用于校验 Coordinator 与 Exchange 生产者；证书 SAN 必须覆盖实际访问地址。 |

Compose YAML 为两台 Worker 各挂载一个磁盘卷并传入资源配置。资源参数在进程启动时生效。`TaskStatus` 和 `/v1/memory` 报告由 Task 保留的序列化 Exchange 应答及待发、未确认输出页。广播页只按生产者保存的一份计入，页释放后余额随之减少。`/v1/memory` 的 `maxBytes` 采用 Worker 的 Exchange 页额度。`GET /v1/xduckdb/metrics` 的 `exchange_prefetch_inflight_bytes` 报告尚在接收的预留额度。DuckDB 算子分配、缓存、HTTP 临时副本及进程 RSS 各有独立生命周期。

DuckDB 触发磁盘溢写额度时，Task 返回 `EXCEEDED_SPILL_LIMIT`。算子或 Parquet 扫描遇到 DuckDB 内存分配失败时返回 `EXCEEDED_LOCAL_MEMORY_LIMIT`。失败信息中的池、溢写及页缓冲数字在 Task 释放资源前采集。池和溢写是 Worker 实例读数。

两组线程预算独立生效。评估并行度时固定数据快照、资源和并发，一次调整一组。用同一份 Worker 二进制运行 TPC-H 对照，给 `--baseline-worker` 指定该二进制并传入 `--baseline-threads 1 2`，即可对比原配置。回退时设置 `XDUCKDB_DUCKDB_THREADS=1` 和 `XDUCKDB_COMPUTE_THREADS=2`，排空后重启 Worker。

### 通过 REST Catalog 规划并读取 S3 Parquet

用公开 [SeaweedFS 4.57](https://github.com/seaweedfs/seaweedfs/releases/tag/4.57) 的 `weed` 和匹配 DuckDB v2.0.0 的官方签名 `httpfs` 扩展，可以在同一套隔离网络中验证 REST Catalog、S3 数据读取及内部 HTTPS。

```sh
bash deploy/java-reference/run_network_iceberg.sh \
  --trino-server /path/to/trino-server-484 \
  --worker build/release/xduckdb-local-worker \
  --seaweedfs /path/to/weed \
  --httpfs /path/to/httpfs.duckdb_extension \
  --output-dir test/localrun/iceberg-tls-s3 \
  --tls --position-delete --schema-evolution --identity-partitions
```

脚本启动专用 SeaweedFS 并生成样本。Java 侧负责写入和变更快照，C++ Worker 使用限定在测试桶的 `Read` 和 `List` 凭据。Native Coordinator 启用 SQL 只读策略。内部注册和交换使用 HTTPS，测试 REST/S3 服务使用隔离网络内的 HTTP。报告核对源数据文件的 S3 前缀、真实 Task 的 HTTPS 路由和每条行集，记录 SeaweedFS 与 `httpfs` 的 SHA256。此模式无需 SQLite JDBC。

加上 `--worker-loss` 可在同一隔离拓扑验证失败和恢复。脚本暂停自己启动的一个 Worker，确认分区 Join 已经向两个节点分配 Task，再终止该进程。它核对查询失败、失败端点和节点摘除，然后在原地址启动替代进程，用同一个 Coordinator 和 Iceberg 快照发起新的 Join 并重新核对行集和 Exchange。故障用例把 Coordinator 远端 Task 通信超时设为 10 秒，执行模式为 `retry-policy=NONE`。

Coordinator 使用 Iceberg REST Catalog 规划快照和 split，Worker 通过 DuckDB `httpfs` 读取 split 指定的对象。Coordinator 的 Catalog 设置 `iceberg.rest-catalog.vended-credentials-enabled=false`。SeaweedFS 4.57 自带 REST Catalog，使用 `iceberg.rest-catalog.security=SIGV4` 并预建 S3 Tables table bucket。原版 Trino 侧其余 Catalog 字段见 `deploy/java-reference/config/iceberg.properties`，按环境设置地址、仓库和身份。

在启动 Worker 前注入 `AWS_ACCESS_KEY_ID`、`AWS_SECRET_ACCESS_KEY`、`AWS_REGION` 和可选的 `AWS_SESSION_TOKEN`。凭据应限定到只读仓库前缀。下载与构建平台和 `v2.0.0` 版本匹配的官方 `httpfs.duckdb_extension`，按以下方式配置。`XDUCKDB_S3_USE_SSL` 默认 `true`，本机明文测试服务可明确设为 `false`。

```sh
export XDUCKDB_HTTPFS_EXTENSION=/absolute/path/to/httpfs.duckdb_extension
export XDUCKDB_S3_PREFIX=s3://xduckdb-tables/
export XDUCKDB_S3_ENDPOINT=127.0.0.1:19066
export XDUCKDB_S3_USE_SSL=false
```

先由 Java Worker 写入并核对两个 Parquet 文件。再用 `verify_native_scan.py` 查询同一快照，分别验证 `SUM` 和 `DISTINCT`。参数 `--warehouse` 指向测试机本地目录，`s3://` 的访问范围由 `XDUCKDB_S3_PREFIX` 单独约束。
