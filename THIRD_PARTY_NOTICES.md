# 第三方声明与直接依赖

本文件记录 XDuckDB 当前公开仓库直接使用、构建或测试引用的主要第三方组件。它是工程可审计入口，
不是完整法律意见，也不替代容器镜像、系统包、传递依赖和二进制发行物的专业许可证审计。

供应链人工核对历史基线是 DuckWorker
`main@82cec68ecef6d3be9b6b829a154fc31ed6edb197`。该 SHA 用于固定早期清单和漏洞证据。
已推送并通过 Run72 三件 Artifact 校验的历史代码身份是
`5fdd5c63e98159f4d77ad8997d82c049755bfc48`；SeaweedFS 4.57 pin 已由
`debdbb36af26c63701809694ecd47d92bb9a8238` 落地。最新远端 SHA、CI、Artifact 和供应链状态以
[`docs/supply-chain.md`](docs/supply-chain.md) 为准，Run72 结论不能迁移到后续提交。Trino
`484@e2d50bb733e193607c44be84ad80ce2430ba1d01`，DuckDB
`v2.0.0@d54cbbe3df17e8e5ce68312f483b4155836112aa` 是本轮依赖合同基线。

## 源码和运行时直接依赖

| 组件 | 用途 | 固定身份 | 许可证入口 |
|---|---|---|---|
| DuckDB | Worker 嵌入式执行引擎和 `libduckdb.so` 构建来源 | `third_party/duckdb` gitlink `d54cbbe3df17e8e5ce68312f483b4155836112aa`，对应 `v2.0.0` | `third_party/duckdb/LICENSE`，MIT |
| DuckDB `httpfs` extension | REST/S3 fixture 和容器运行时访问 S3 兼容对象存储 | `https://extensions.duckdb.org/v2.0.0/linux_amd64/httpfs.duckdb_extension.gz`，SHA256 `ee6c7d7e60a5da1b6f6bf6156b4298b55ddce0496a5bfe628bd6ab6d47eb8e3e` | 随 DuckDB extension 发行物，分发前需按上游包核对 |
| Ubuntu 24.04 base image | Docker 构建和运行基础镜像 | `ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2` | Ubuntu 镜像内各系统包许可证 |
| OpenSSL / libssl | HTTPS、证书和内部通信验证 | 由 Ubuntu `libssl-dev` / `libssl3t64` 提供 | Ubuntu 包元数据与 OpenSSL 上游许可证 |
| GNU libstdc++ | C++ 运行时 | 由 Ubuntu `libstdc++6` 提供 | Ubuntu 包元数据与 GCC Runtime Library Exception |

## 测试与 CI 直接下载

下列组件用于公开 CI、互操作验证或本地 fixture。它们不作为 XDuckDB 源码 vendored 到仓库中。

| 组件 | 用途 | 固定身份或完整性 | 许可证入口 |
|---|---|---|---|
| Trino server 484 | 原版 Coordinator / Java Worker 对照 | `https://github.com/trinodb/trino/releases/download/484/trino-server-484.tar.gz`，SHA256 `4b2d05f2e52fcc156b2f137cabc886353e5dde782d12bf71e290ffc13463b81a`；源码 ref `e2d50bb733e193607c44be84ad80ce2430ba1d01` | Trino Apache-2.0 |
| Eclipse Temurin JDK 25.0.2+10 | CI 中运行 Trino 484 | `OpenJDK25U-jdk_x64_linux_hotspot_25.0.2_10.tar.gz`，SHA256 `987387933b64b9833846dee373b640440d3e1fd48a04804ec01a6dbf718e8ab8` | OpenJDK / Temurin 发行物许可证与 notice |
| SQLite JDBC 3.51.1.0 | Iceberg JDBC Catalog fixture | `sqlite-jdbc-3.51.1.0.jar`，SHA256 `29eda0d1e5ab235b0f1baad05c531106c59c4a72c92a51a4b9c1a4e4c84abffe` | Xerial SQLite JDBC 上游许可证和 bundled SQLite 声明 |
| SeaweedFS 4.57 | REST/S3 fixture 对象存储 | `linux_amd64.tar.gz`，SHA256 `e20d33496bb982551add00186127794731c61933f49d50e3c37ffbc80853cee9`；Compose 镜像 `chrislusf/seaweedfs:4.57@sha256:ac75168c58bd25cb9a01ae7e41647373c53a20894ed5696f3aa2d17f12a29e6f` | SeaweedFS 上游许可证 |
| Trino Docker image | Compose 演示 Coordinator 和 Java 对照 | `trinodb/trino:484@sha256:0d22d9d4333a49dbb3194118d9a14e6726ed90f7eb76afdfe883df90a8b6ece1` | Trino 镜像和其基础镜像内许可证 |

## 未闭合边界

- 本文件没有枚举 Ubuntu apt 包、Trino 运行时 jar、SeaweedFS 镜像、SQLite JDBC 传递内容或 DuckDB
  extension 的完整传递许可证。
- 当前仓库尚未提交 CycloneDX / SPDX 完整 SBOM，也未执行容器漏洞扫描、依赖漏洞扫描、license
  scanner、cosign/sigstore、SLSA provenance 或法律审查。
- 生产或二进制再分发前，应基于最终镜像 digest 重新生成 SBOM、漏洞报告和许可证归集，并保留审批记录。
