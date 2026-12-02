# XDuckDB · 面向 Iceberg 的原生 Trino Worker

XDuckDB 的目标是在原版 Trino Coordinator 下运行独立的 C++ Worker。Trino 负责 SQL、Catalog、Iceberg 快照和 Task 编排，Worker 嵌入 DuckDB 执行分配给自己的计划与文件范围。

## 当前可验证范围

- Trino 协议源码基线为公开 release [484](https://github.com/trinodb/trino/releases/tag/484)。
- 官方 [DuckDB v2.0.0](https://github.com/duckdb/duckdb/releases/tag/v2.0.0) 作为 `third_party/duckdb` 子模块固定到 `d54cbbe3df17e8e5ce68312f483b4155836112aa`。
- C++ 组件解析 484 的追加表 Parquet split，按 Parquet 字段 ID 和 split 半开区间读取一个可空 BIGINT 列。
- 未压缩、未加密的单 `LONG_ARRAY` 列已提供 Trino 484 Java 序列化器双向对照。
- 单 Fragment 的 Iceberg 扫描支持增量 split、按页拉取、应答和背压。两份原版 Coordinator 生成的扫描任务已经过本机 HTTP 回放，与 Java Worker 对账。
- 下一阶段验收原版 Coordinator 直连、分布式交换、对象存储读取和 HDFS。

## 从源码构建和验证

```sh
git submodule update --init --recursive
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
CMAKE_BUILD_PARALLEL_LEVEL=6 cmake --build build/release --parallel 6
ctest --test-dir build/release --output-on-failure
```

测试用固定 DuckDB 版本在本地生成包含字段 ID 和多个行组的真实 Parquet 文件，并检查相邻 split 合并后是否漏行、重读或丢失 NULL。HTTP 用例生成一百万行验证增量消费和结果回收。

用公开 Trino 484 的 server `lib/` 和 Java 25 验证 Page 兼容性：

```sh
bash tests/page-oracle.sh /path/to/trino-server-484/lib \
  build/release/iceberg_split_test test/localrun/page-oracle
```

## 两个公开仓库

- [XDuckDB](https://github.com/enjay-s/XDuckDB) 存放 Worker 实现、测试和构建入口。
- [Trino](https://github.com/enjay-s/trino) 用于跟踪公开 Trino 基线与需要独立评审的兼容工作。上游为 [trinodb/trino](https://github.com/trinodb/trino)。

## 原版 Trino 的 Iceberg 对照入口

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
python3 deploy/java-reference/record_task_updates.py --port 18973 \
  --worker-port 18971 --worker-port 18972 --output captured.ndjson
```

运行扫描 SQL 后，用 Java 返回的 Query ID 和原始行集运行回放。仓库目录对应 Trino `fs.local.location`。回放为每个 Task 启动一个仅监听本机的 `xduckdb-local-worker` 实例。

```sh
python3 tests/replay_trino_scan.py --worker build/release/xduckdb-local-worker \
  --warehouse "$WAREHOUSE" --requests captured.ndjson \
  --query-id "$QUERY_ID" --expected "$EXPECTED_ROWS_JSON" --output replay.json
```
