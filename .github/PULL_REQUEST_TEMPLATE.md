## 背景

说明要解决的问题、对应 Trino 484 协议或计划形态、触发条件和限制。

## 行为变化

-

## 改动范围

- 代码：
- 测试或 Runner：
- 文档：
- 配置或 CI：

## 评审与合入治理

- [ ] 已有维护者或 CODEOWNERS 对应 owner 复核；协议、执行、资源、安全、CI 或部署改动不得自审合入。
- [ ] 如果 GitHub branch protection 尚未启用 required review / code-owner review，本 PR 已在说明中记录替代审批证据。
- [ ] 如果改动直接进入 `main`，已说明为什么不能通过 PR，并补齐同等的事后审计、CI 和回滚记录。

## 验证

| Gate | 命令 | 结果 |
|---|---|---|
| 差异检查 | `git diff --check` |  |
| 聚焦构建 | `CMAKE_BUILD_PARALLEL_LEVEL=<jobs> cmake --build build/release --parallel <jobs>` |  |
| 聚焦测试 |  |  |
| 文档链接 | 在仓库根目录检查变更 Markdown 中的相对路径、锚点和代码引用 |  |

请填写真实命令、退出码和结果。注释-only 改动应说明注释剥离等价审计，不得把 R45 或其他 SHA 的 CI 结果迁移到新提交。

## 风险与回滚

说明协议兼容性、资源、并发、生命周期、性能和回滚方式。

## 安全与敏感信息

确认没有提交凭据、私钥、签名 URL、完整 QueryInfo、生产日志或大型本地产物。
