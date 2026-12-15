# XDuckDB 文档索引

本目录是 XDuckDB 仓内面向使用者和维护者的文档入口。代码事实以当前源码和 Git 身份为准，长期结论按主题只保留一个正文 SSOT。

## 阅读顺序

| 目标 | 文档 |
|---|---|
| 第一次运行或查看命令 | [项目 README](../README.md) |
| 理解进程、HTTP、TaskUpdate、线程和数据链路 | [架构与执行合同](architecture.md) |
| 查询 HTTP 路由、状态码、响应头和出站 client | [HTTP 接口合同](api.md) |
| 查询环境变量、默认值、资源和开关边界 | [配置参考](configuration.md) |
| 判断 Trino、Iceberg、类型、算子和交换能力 | [兼容性矩阵](compatibility.md) |
| 逐项核对表达式、函数、运算符、类型、窗口和算子边界 | [计划能力矩阵](capability-matrix.md) |
| 逐字核对 Trino functionId、窗口签名和绑定入口 | [functionId 精确签名合同](function-signatures.md) |
| 定位 TaskUpdate、Fragment、表达式、函数、运算符和类型解析 | [TaskUpdate 与计划解析合同](plan-parsing.md) |
| 按表达式、函数、运算符、类型、节点和执行 lowering 定位扩展 owner | [计划分类与扩展地图](plan-categories.md) |
| 统一函数注释、所有权和生命周期审计标准 | [企业级函数注释与合同审计](comment-contracts.md) |
| 核对第三方依赖、下载完整性和供应链缺口 | [供应链与第三方依赖审计入口](supply-chain.md) |
| 读取 SPDX 直接依赖种子清单 | [SPDX 2.3 seed](direct-dependencies.spdx.json) |
| 按企业准出 Gate 核对 CI、Artifact、正确性、资源、安全和灰度 | [企业发布准出清单](release-readiness.md) |
| 部署、资源、排障、排空和滚动替换 | [部署与运维](operations.md) |
| 定位源码、扩展表达式/函数/算子/类型和选择回归 | [开发指南](../CONTRIBUTING.md) |
| 私下报告漏洞和核对部署安全边界 | [安全政策](../SECURITY.md) |
| 协作行为与私下报告渠道 | [行为准则](../CODE_OF_CONDUCT.md) |

## 文档边界

`architecture.md` 回答系统如何组织、数据如何流动以及失败和生命周期如何收敛。`api.md` 回答具体 HTTP 接口和响应合同。`configuration.md` 回答启动参数、环境变量、默认值和硬边界。`compatibility.md` 冻结已验证的版本、能力和生产边界。`operations.md` 记录部署、观测、资源和恢复操作。`CONTRIBUTING.md` 面向代码修改和测试选择。
`capability-matrix.md` 是表达式、函数、运算符、类型、窗口和计划节点的逐项绑定清单，`compatibility.md` 保留版本、拓扑、验证层级和生产边界。
`function-signatures.md` 冻结当前白名单标量、聚合、窗口函数和运算符的完整 Trino functionId，防止只按函数名误判兼容。
`plan-parsing.md` 是 TaskUpdate 到 `BigintScanPlan` 的解析顺序、分类入口、所有权和错误分流合同。
`plan-categories.md` 是表达式、函数、运算符、类型、节点和执行 lowering 的分类地图与扩展顺序，不重复逐项能力状态。
`comment-contracts.md` 是公开头文件和复杂实现的注释分级、生命周期问题和 token 等价审计入口。
`supply-chain.md` 是直接依赖、下载完整性、第三方声明和企业供应链缺口的审计入口。
`direct-dependencies.spdx.json` 是同一直接依赖集合的 SPDX 2.3 seed document，不是完整 SBOM。

不要在多个文档中复制同一份完整接口表或能力矩阵。接口变化先改 `api.md`，能力或验证范围变化先改 `compatibility.md`，再在 README 和系统页保留摘要与链接。

## 图形

[运行时架构图](assets/duckworker-runtime-architecture.svg) 展示进程边界、控制面、数据面、线程和资源 owner。[TaskUpdate 解析与执行分层图](assets/taskupdate-parsing-flow.svg) 展示 HTTP、协议解码、Fragment 绑定、Task 执行和错误分流。图中的版本和验收状态以兼容性矩阵为准。

## 外部验收证据

使用者应以本仓 `docs/`、README、兼容性矩阵、发布准出清单和 GitHub Actions 结果为准。CI Artifact、TPC-H 对账结果和 Compose 日志用于核对精确提交；问题复现时应提供可脱敏的命令、输入摘要、退出码、QueryId、Task ID 和制品校验和，不要提交凭据、完整 QueryInfo 或私有环境日志。
