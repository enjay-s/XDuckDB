# 安全报告与边界

## 报告安全问题

请优先通过 GitHub 的 [Private Security Advisories](https://github.com/enjay-s/XDuckDB/security/advisories/new)
私下报告可利用的安全问题。报告中请包含影响版本或提交、复现步骤、最小请求或样本、预期影响，
以及可用于验证的 QueryId、Task ID 或日志片段。不要在公开 Issue、Pull Request 或讨论中披露
可利用细节、凭据、完整 QueryInfo 或生产日志。

如果无法使用 GitHub Security Advisories，请在公开 Issue 中只说明问题类别和联系方式，避免提交
攻击载荷、密钥、证书、完整请求体或敏感数据。

## 支持范围

当前项目处于公开互操作验证阶段。`main` 分支是当前开发和验证主线，历史提交和未发布分支不保证
获得安全补丁。使用生产环境前，请固定已经完成完整验证的提交或镜像 digest，并按部署指南配置
内部网络、TLS、共享密钥、对象存储最小权限和日志访问控制。

生产或二进制再分发前，还需要核对[第三方声明](THIRD_PARTY_NOTICES.md)和
[供应链审计入口](docs/supply-chain.md)，其中包含一份
[SPDX 直接依赖种子清单](docs/direct-dependencies.spdx.json)。当前仓库只维护直接依赖和主要下载项
的工程锚点；完整 SBOM、传递许可证归集、容器漏洞扫描、依赖漏洞扫描、供应链签名和法律审查必须由
发布流程单独闭合。

## 部署安全合同

- DuckWorker 是 Trino 集群的内部计算节点，不应直接暴露到公网。Coordinator、Worker 和 Exchange
  Peer 之间应使用隔离网络、防火墙或安全组限制来源。
- 非回环部署必须设置数字 IPv4 地址和 `XDUCKDB_EXCHANGE_PEERS` 白名单，并使用
  `XDUCKDB_TRINO_SHARED_SECRET` 与 TLS 证书、私钥、CA。证书 SAN 应覆盖实际通告地址。
- S3、REST Catalog 和其他对象存储凭据只从部署环境或受控 secret 注入。不要把访问密钥、临时
  token、TLS 私钥或完整凭据写入命令行、仓库、配置样例、日志或文档。
- Worker 默认不信任动态过滤、交换加密 key 和 speculative execution 等当前未收敛的协议面。
  部署时应保持 Trino 配置中的相关能力关闭，并以 `docs/compatibility.md` 记录的协议组合为准。
- 日志和 Artifact 可能包含查询文本、对象路径、Task 地址和错误上下文。共享日志前应脱敏并保留
  受控访问记录。

## 安全修复流程

安全修复应先在最小范围内复现，再增加拒绝、认证、资源限制或错误透传测试。修复提交应绑定精确
基线 SHA，运行与风险匹配的聚焦测试、构建和公开 CI。若问题涉及 Trino 协议、依赖库或 DuckDB，
还应同时记录上游版本、补丁来源和消费方升级要求。
