# 企业发布准出清单

本文把 DuckWorker 从“公开 CI 可演示”到“企业生产替换 TrinoWorker”的验收条件拆成独立 Gate。能力说明见[兼容性矩阵](compatibility.md)，协议合同见 [HTTP 接口](api.md)和[架构合同](architecture.md)，部署与回滚见[运维指南](operations.md)，安全漏洞处置见[安全政策](../SECURITY.md)。供应链 SBOM、依赖清单和审计入口由独立 owner 维护，本文只定义准出 Gate，不把尚未进入当前提交的文档作为已发布事实源。

## 当前判定

当前状态是 `PARTIAL`。DuckWorker 已能在冻结的 Trino 484 专用只读集群中承担多数 TPC-H 和 Iceberg v2/Parquet 查询形态，并具备 TaskUpdate、Direct Exchange、Page 编解码、结果缓冲、HTTPS、停机排空和故障分类合同。公开 CI、Artifact、本地 CTest 和差分证据可以证明特定 SHA 在特定测试拓扑中的行为，不能替代生产环境的跨主机、数据规模、长稳、安全和回滚验收。

当前公开 CI 权威身份是 `main@93faf623348f821b4d1dfdf011c3d2a5707ed86c` 的 Run83 [`48636879043`](https://github.com/enjay-s/XDuckDB/actions/runs/48636879043)。该 Run 已 `Success`，四 Job 全成功，三件 Artifact 的 digest 和内容均闭合。此层判定为 `VERIFIED`，企业生产替换仍为 `PARTIAL`。

当前远端 HEAD 为文档提交 `0ac5929d06e58710ee3da790035716cf91c08b7c`，其 Run85 [`48646210504`](https://github.com/enjay-s/XDuckDB/actions/runs/48646210504) 在 R331/R332 复核时仍未终态。R326/R327 已闭合该 SHA 的 reference Artifact `16456592423`，ZIP SHA256 `6e3e3669150e5573fd154f34ac1bb02580f4558529523c501c3c0d752eba6fb4` 和 QueryId `20261210_210043_00005_z2f3e` 行集；`test` 与 `native-compose` Job 仍运行，主链路与 native-compose Artifact 尚未出现。R332 又在匹配 GCC 11 运行库的本地构建上完成 CTest `5/5 PASS`、Python 差分 `27/27 OK` 和最新文档静态 Gate，但该证据不替代精确 SHA 的 GitHub CI。精确 HEAD Gate 因此继续记为 `PARTIAL/RUNNING`。上一 HEAD `ff863ae` 的 Run84 [`48644720156`](https://github.com/enjay-s/XDuckDB/actions/runs/48644720156) 仅保留 reference 层历史证据。

每次评审必须先记录以下身份，不能用旧 SHA 的成功替代新 SHA：

```text
XDuckDB commit
remote refs/heads/main readback
GitHub Actions run id and conclusion
test / native-compose / java-reference job conclusions
artifact names, ids, digests and content assertions
Trino commit
DuckDB submodule commit
image digest and loaded libduckdb digest
```

## 必须闭合的 Gate

| Gate | 通过条件 | 当前证据边界 |
|---|---|---|
| 精确提交 CI | 当前 `main` SHA 的四个公开 Job 全部终态成功，而不是仅最近一次历史 Run 成功。 | `93faf62` / Run83 已闭合；`0ac5929` / Run85 在 R332 仍运行，只有 reference 局部通过。 |
| Artifact 完整性 | 下载 Artifact，校验 ZIP/SHA256 与 GitHub digest，检查 `identity.json` 中源码 SHA、dirty 状态、DuckDB/镜像身份。 | Run83 三件 Artifact 已逐项闭合；Run85 reference 已闭合，主链路和 native-compose 待出现。 |
| 正确性差分 | 与原版 Trino Java Worker 使用同一 Iceberg 快照比较结果、类型、NULL、重复行和错误类别。 | 已覆盖 TPC-H tiny/SF1/SF10、布尔、删除、schema/partition evolution、集合运算和窗口等；生产数据形态仍需抽样。 |
| 路由证据 | 每个数据 Stage 和 Task 记录实际 Worker、实例、终态、split 数和交换量。 | 单机双 Worker 和 Compose 已验证；跨物理主机待验收。 |
| 协议兼容 | TaskUpdate、output buffers、TaskStatus、Page token、ACK、DELETE、失败头和 JWT/TLS 与 Trino 484 一致。 | 有 Java Page oracle、HTTP 组件测试、token gap 测试和真实 Coordinator 差分。 |
| 资源与背压 | Query/Node Exchange 额度、DuckDB memory limit、spill、RSS、HTTP 副本和 cgroup 口径分别测量。 | 有资源限额和余额回收测试；等资源、等规格和长期内存曲线待补。 |
| 稳定性 | 并发、慢消费者、网络中断、Worker 掉线、Task 取消、SIGTERM/SIGINT、重复 POST 和迟到 DELETE 均有确定终态。 | 多项故障注入和排空测试已通过；完整故障矩阵和长稳泄漏未闭合。 |
| 性能 | 固定快照、硬件、CPU 绑定、缓存、并发和资源配置下与 Java Worker 配对，报告墙钟、CPU、RSS、交换量和 P50/P95/P99。 | 有小型配对和 SF1/SF10 结果；不等同于企业等资源性能准出。 |
| 安全 | JWT、TLS、Exchange peer 白名单、只读访问控制、凭据注入、日志脱敏和私钥扫描通过。 | 有 HTTPS/白名单/写入拒绝测试；生产安全评审、密钥管理和认证审计未闭合。 |
| 供应链 | 源码 SBOM、镜像层 SBOM、漏洞分诊、许可证归集、依赖签名/provenance、镜像 digest 和构建可复现性闭合。 | 已有源码/依赖 SBOM、漏洞扫描和对象存储候选版本证据；Trino 与对象存储历史漏洞仍需 owner 决策，最终镜像扫描未闭合。 |
| 发布治理 | 分支保护、required review、CODEOWNERS、CI 必需检查、签名提交、发布说明和回滚演练启用。 | 仓内已有治理模板和流程；公开 `main` 是否强制 review/protection 需平台配置确认。 |
| 灰度与回滚 | 支持按节点摘除、在途 Task 排空、新旧镜像并存、回退到已知 SHA，并验证新查询恢复。 | 已有进程/Compose 排空和换版演练；生产 canary、流量比例、监控阈值和自动回滚需人工批准。 |
| 可观测性 | QueryId、Stage/Task、错误码、exchange timing、资源计数、日志和指标可关联且不含凭据。 | 有 `/v1/xduckdb/metrics`、exchange-timing 和 Runner 证据；生产监控看板和告警未在本仓闭合。 |
| 数据与环境 | 在目标 Catalog、HDFS/S3、真实表、分区、删除文件、压缩和权限模型上完成只读验收。 | 当前主要是公开 Iceberg REST/SQLite/S3 兼容 fixture 和 SeaweedFS；生产 Catalog/HDFS 未验证。 |

## 发布候选建议顺序

1. 冻结 Trino、DuckDB、镜像基础层和公开依赖版本，生成不可变镜像 digest。
2. 在隔离环境复现精确 SHA 的完整 CI 和三件 Artifact 断言。
3. 选择一个只读、低风险 Catalog 和少量代表性查询，与 Java Worker 同快照对账。
4. 先接入一个 Coordinator 的影子节点或少量只读 Query，不立即承担全部流量。
5. 观察 Task 失败率、结果差分、P95、资源水位、Exchange 重试、RSS 和 spill。
6. 完成节点摘除、SIGTERM 排空、镜像回退和 Coordinator 节点发现恢复演练。
7. 由安全、数据平台和业务 owner 分别接受剩余风险后，再扩大流量。

## 明确非目标

- 不修改 Trino Coordinator 源码不代表支持任意 Trino 版本；升级必须重新取得真实 TaskUpdate 和 Page oracle。
- 不支持 DDL、DML、MERGE、Iceberg v3 deletion vectors、非 Parquet 文件格式或任意 Connector。
- `retry-policy=NONE` 下，Worker 掉线会使在途查询失败；替代 Worker 只保证新查询可恢复，不迁移原 Task。
- 单机或单 Compose 网络中的成功不能证明跨物理主机、跨可用区或生产网络策略下的行为。
- 注释、文档和小型组件测试通过不能替代精确 SHA 的完整 CI、Artifact 和端到端路由证据。

## 交付结论格式

每次准出评审应给出 `VERIFIED`、`PARTIAL`、`BLOCKED` 或 `NOT_RUN`，并逐项绑定命令、退出码、SHA、Run、Artifact、QueryId、证据路径和未覆盖边界。只有代码存在、HTTP 200、单个 Query 成功或历史 Run 成功，都不能单独标记企业生产 `VERIFIED`。
