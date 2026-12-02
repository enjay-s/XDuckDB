# XDuckDB · 面向 Iceberg 的原生 Trino Worker

XDuckDB 的目标是在原版 Trino Coordinator 下运行独立的 C++ Worker。Trino 负责 SQL、Catalog、Iceberg 快照和 Task 编排，Worker 嵌入 DuckDB 执行分配给自己的计划与文件范围。

## 当前可验证范围

- Trino 协议源码基线为公开 release [484](https://github.com/trinodb/trino/releases/tag/484)。
- 官方 [DuckDB v2.0.0](https://github.com/duckdb/duckdb/releases/tag/v2.0.0) 作为 `third_party/duckdb` 子模块固定到 `d54cbbe3df17e8e5ce68312f483b4155836112aa`。
- C++ 组件解析 484 的追加表 Parquet split，按 Parquet 字段 ID 和 split 半开区间读取一个可空 BIGINT 列。
- 未压缩、未加密的单 `LONG_ARRAY` 列已提供 Trino 484 Java 序列化器双向对照。
- 当前为组件开发阶段。原版 Coordinator 节点发现、Task HTTP 生命周期、Page/Block、跨机交换、对象存储读和 HDFS 端到端在后续验收范围内。

## 从源码构建和验证

```sh
git submodule update --init --recursive
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
CMAKE_BUILD_PARALLEL_LEVEL=6 cmake --build build/release --parallel 6
ctest --test-dir build/release --output-on-failure
```

测试用固定 DuckDB 版本在本地生成包含字段 ID 和多个行组的真实 Parquet 文件，并检查相邻 split 合并后是否漏行、重读或丢失 NULL。当前 TaskUpdate 样本为根据公开源码构造的组件用例，原版 Coordinator 发出的实际请求单独验收。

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
