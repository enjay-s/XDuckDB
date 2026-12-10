# 供应链与第三方依赖审计入口

本页给维护者和部署者提供一个固定入口，用来核对 XDuckDB 当前直接依赖、下载完整性、第三方声明和
未闭合的企业级供应链门禁。它不替代完整镜像 SBOM、漏洞修复分诊、许可证扫描或法律审查。

## 当前基线

| 项 | 当前身份 |
|---|---|
| XDuckDB 供应链人工核对基线 | `main@82cec68ecef6d3be9b6b829a154fc31ed6edb197` |
| XDuckDB 当前已推送且通过 Run71 的身份 | `main@915ed35fb023d1cbe099fcce74832e63e1b94f5b` |
| 当前工作树候选 | SeaweedFS 4.57 pin、`nameMappingJson`/storage properties 兼容与本页清单更新；提交前不拥有正式 SHA |
| Trino 协议和测试基线 | `484@e2d50bb733e193607c44be84ad80ce2430ba1d01` |
| DuckDB 子模块 | `v2.0.0@d54cbbe3df17e8e5ce68312f483b4155836112aa` |
| Docker base image | `ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2` |

`82cec68` 是 R56 供应链审计和 SPDX seed 的历史固定基线，不表示当前代码 HEAD。依赖版本、
digest 和漏洞证据可以继续由该清单追踪，但 Run71 的 CI/Artifact 结论只绑定
`915ed35`；本工作树候选提交后必须以新 SHA 重跑 CI 和供应链 Gate，不能把两个身份的证据互相迁移。

## 受控文件

| 文件 | 用途 |
|---|---|
| [第三方声明](../THIRD_PARTY_NOTICES.md) | 人工可读的直接依赖、测试 fixture 和未闭合许可证边界。 |
| [机器可读依赖清单](dependency-manifest.json) | 当前直接依赖、固定版本、digest、许可证入口和已知缺口。该文件不是完整 SBOM。 |
| [SPDX 直接依赖种子清单](direct-dependencies.spdx.json) | SPDX 2.3 JSON seed document，只覆盖仓库可见的直接依赖；不是完整 SBOM。 |
| [Dockerfile](../Dockerfile) | 固定 Ubuntu 基础镜像、DuckDB gitlink、`httpfs` extension SHA256 和运行时包集合。 |
| [GitHub Actions workflow](../.github/workflows/build.yml) | 固定 Trino server、Temurin JDK、SQLite JDBC、SeaweedFS、DuckDB `httpfs` extension 和 Trino 源码 checkout。 |
| [安全政策](../SECURITY.md) | 生产前固定已验证提交或镜像 digest、TLS/secret/object-storage 最小权限和日志脱敏边界。 |

## 已具备的工程锚点

- 项目自身许可证为 Apache-2.0，入口是 [LICENSE](../LICENSE)。
- DuckDB 子模块固定到官方公开仓 `v2.0.0` 对应提交，仓内保留上游 MIT [LICENSE](../third_party/duckdb/LICENSE)。
- Trino 484 只作为协议、Coordinator、Java Worker 和测试 SQL 基线使用；源码 checkout 和 release
  tarball 都固定到公开 release 身份。
- 容器、Compose 和 CI 中主要外部镜像或下载项已有 digest / SHA256 校验。
- GitHub Actions 对源码 checkout 使用 `persist-credentials: false`，避免把 workflow token 持久写入工作树。
- `direct-dependencies.spdx.json` 将同一直接依赖集合转成 SPDX 2.3 JSON，方便后续接入 SBOM
  工具链；该文件仍是 seed document，不枚举传递依赖或扫描结果。

## 未闭合的企业供应链门禁

| 门禁 | 当前状态 | 需要补的证据 |
|---|---|---|
| 完整 SBOM | `PARTIAL` | 当前只有直接依赖 SPDX seed；仍需基于最终源码和镜像生成完整 CycloneDX 或 SPDX SBOM，并保留生成工具版本、命令和 checksum。 |
| 传递许可证归集 | `PARTIAL` | 汇总 Ubuntu apt 包、Trino runtime jars、SQLite JDBC bundled native 内容、SeaweedFS 镜像和 DuckDB extension 的许可证与 notice。 |
| 容器漏洞扫描 | `NOT_RUN` | 对最终镜像 digest 执行漏洞扫描，记录严重级别、例外和修复计划。 |
| 依赖漏洞扫描 | `PARTIAL_WITH_FINDINGS` | R61 已用 `grype v0.104.1` 和官方 DB `v6.1.10` 扫描源码目录 Syft SBOM 与本地 CI 依赖 Syft SBOM。源码、SQLite JDBC 和 DuckDB `httpfs` 为 0 命中；Trino server 484 有 310 个 matches（Critical 20 / High 223），SeaweedFS `weed` 4.25 有 135 个 matches（Critical 13 / High 84）。R62 已把 445 个 matches 去重为 207 个唯一 target/package/version/vulnerability/fix 组合；Critical/High 唯一组合 150 个，其中 148 个有 fix version，2 个无 fix version。R65 已只读下载 SeaweedFS 4.57 release asset，并对候选 `weed` 二进制生成 Syft/SPDX/CycloneDX SBOM 与 Grype 复扫；结果为 1 个 Unknown finding，Critical/High/Medium/Low 均为 0。R66 工作树已把 CI 下载、Compose 镜像、依赖清单、SPDX seed 和第三方声明同步到 SeaweedFS 4.57，但尚未提交、未推送，也未跑 GitHub Actions、完整 Compose Artifact 和最终镜像扫描。Trino server findings 属于 Coordinator/Java Worker 发行包输入，当前拓扑仍依赖 Trino Coordinator，不能判为无关；SeaweedFS `weed` 属于 REST/S3 fixture、CI 和 demo object store，生产是否受影响取决于是否交付或复用该组件。仍需对最终镜像和生产部署输入扫描，并对这些发现做升级、误报/可利用性分诊、安全 owner 接受或 VEX。 |
| 供应链签名和 provenance | `NOT_RUN` | 验证 release asset provenance、cosign/sigstore 或 SLSA provenance；当前只固定 digest，不证明来源签名。 |
| 法律审查 | `NOT_RUN` | 由项目 owner 或法律/合规 owner 对再分发范围做人工确认。 |

## 维护规则

1. 新增源码依赖、镜像、下载二进制、CI 工具或运行时包时，同时更新
   [第三方声明](../THIRD_PARTY_NOTICES.md)、[机器可读依赖清单](dependency-manifest.json) 和
   [SPDX 直接依赖种子清单](direct-dependencies.spdx.json)。
2. 变更版本、URL、digest 或 git ref 时，应先更新验证命令，再更新本文和对应 README 导航。
3. 如果某项依赖只用于 fixture 或 CI，应在用途中明确说明，不把测试依赖误写成生产运行依赖。
4. 发布或生产前仍需按“未闭合的企业供应链门禁”补齐最终镜像 SBOM、漏洞修复分诊、许可证归集和审批证据。

## R66 SeaweedFS 4.57 pin 更新候选

R66 已在工作树中把 SeaweedFS fixture 从 `4.25` 更新到 `4.57`，覆盖 CI 下载、Java reference
Compose、Native Compose、rollout 默认镜像、dependency manifest、SPDX seed、第三方声明和使用说明。
镜像 pin 使用 Docker registry 读回的 OCI index digest
`sha256:ac75168c58bd25cb9a01ae7e41647373c53a20894ed5696f3aa2d17f12a29e6f`，与既有 4.25
pin 方式保持一致；linux/amd64 子 manifest digest 为
`sha256:565d076faa982b4bf170651ca9431c9d5a55340b557a195c36bb8f0540027580`，仅作为核对信息。
证据位于
`test/detail/duckworker/2026-12-10-r66-seaweedfs-pin-update/`，包含 manifest、summary、registry
readback、diff-stat、4.25 残留扫描和 checksum。

该更新仍不是企业准出：本地静态门禁和清单门禁已通过，但还必须跑 GitHub Actions、Artifact
digest/content 校验、Compose 功能验证、最终镜像层 SBOM、Grype 复扫和安全 owner 分诊。

## R65 SeaweedFS 4.57 候选扫描

R65 继续“升级 fixture”路径，只读下载 SeaweedFS `4.57` 的 `linux_amd64.tar.gz` release asset，
并对解出的候选 `weed` 二进制生成 SBOM 和 Grype 扫描。工作区证据位于
`test/detail/duckworker/2026-12-10-r65-seaweedfs-candidate-scan/`。

| Target | Matches | Critical | High | Medium | Low | Unknown |
|---|---:|---:|---:|---:|---:|---:|
| R62 SeaweedFS `weed` 4.25 | 135 | 13 | 84 | 34 | 2 | 2 |
| R65 SeaweedFS `weed` 4.57 candidate | 1 | 0 | 0 | 0 | 0 | 1 |

候选 asset SHA256 为 `e20d33496bb982551add00186127794731c61933f49d50e3c37ffbc80853cee9`，
二进制版本为 `version 30GB 4.57 7ccf7edddc94ae5a5a86ba8fa34acefbb8a706e1 linux amd64`，
二进制 SHA256 为 `74bf91ab20d1ef4fb13de50ff516519f99d97fecf62977b29dba1297b04341bd`。唯一
残留 finding 是 `GO-2026-5932` / `golang.org/x/crypto v0.58.0`，Severity 为 `Unknown`，
有 fix version `0.58.1-0.20261009181718-2f1f834330b2`。

该结果在 R66 中已进入工作树 pin 更新候选；但在本地静态门禁、CI、Compose、Artifact、最终镜像层
SBOM 和生产部署扫描闭合前，本页的企业供应链状态仍为 `PARTIAL_WITH_FINDINGS`。

## R62 漏洞发现分诊摘要

R62 只做离线去重、package rollup 和用途归因，不升级依赖、不生成 VEX，也不判定误报或可利用性。
工作区证据位于 `test/detail/duckworker/2026-12-10-r62-vulnerability-triage/`。

| Target | 用途边界 | Matches | Unique | Critical/High unique | 有修复版本 | 无修复版本 |
|---|---|---:|---:|---:|---:|---:|
| Trino server 484 | Coordinator/Java Worker 发行包输入；XDuckDB 仍依赖原版 Trino Coordinator 和 Java reference/test topology。 | 310 | 72 | 53 | 53 | 0 |
| SeaweedFS `weed` | REST/S3 fixture、CI 和 demo object store 输入；若企业生产使用外部对象存储替代，生产面风险不同，但 demo/CI artifact 或再分发仍需治理。 | 135 | 135 | 97 | 95 | 2 |

下一步必须按包升级或替换 Trino/SeaweedFS 输入，重新生成 SBOM 并复扫；对两个无修复版本的
SeaweedFS `github.com/hamba/avro/v2 v2.31.0` High findings 做安全 owner 分诊或 VEX/风险接受。
本页的 `PARTIAL_WITH_FINDINGS` 不代表生产准出。

## R63 漏洞修复策略计划

R63 只把 R62 findings 拆成可执行治理路径，不升级依赖、不替换镜像、不生成 VEX，也不声明 findings
已修复。工作区证据位于 `test/detail/duckworker/2026-12-10-r63-vulnerability-remediation-plan/`。

| Target | 必须决策 | 当前边界 |
|---|---|---|
| Trino server 484 | 在“保持 484 并安全分诊 / 可审计 484 patch 或 rebuild / 验证后升级 Trino release”中选择一条。 | Trino server 是 Coordinator/Java Worker 发行包输入，仍属于产品控制面和测试运行时；当前本地 `code/trino` 只有 tag `484`，远端 tag/release 查询受 GitHub proxy `HTTP 502` 阻断，本轮未选升级版本。 |
| SeaweedFS `weed` | 在“升级 fixture / 替换 fixture / 从生产和发布包排除并接受 demo 风险”中选择一条。 | R66 工作树已选择“升级 fixture”并把直接 pin 更新到 `4.57`；R65 扫描显示 Critical/High/Medium/Low 均为 0，Unknown 为 1。但该更新尚未提交、未推送，未跑 CI/Compose/Artifact，也未扫描最终镜像。 |

任何输入变更都必须同步更新 workflow、dependency manifest、SPDX seed、第三方声明、本文、README /
SECURITY 导航、Compose 与 runner pin，然后重新生成源码/CI 依赖/最终镜像 SBOM，重新跑 Grype，并跑
匹配风险的 GitHub Actions 与 Artifact digest/content 校验。两个无 fix version 的
SeaweedFS `github.com/hamba/avro/v2 v2.31.0` High findings 需要安全 owner 分诊、VEX 或风险接受。
