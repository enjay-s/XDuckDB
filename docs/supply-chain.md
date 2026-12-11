# 供应链与第三方依赖审计入口

本页给维护者和部署者提供一个固定入口，用来核对 XDuckDB 当前直接依赖、下载完整性、第三方声明和
未闭合的企业级供应链门禁。它不替代完整镜像 SBOM、漏洞修复分诊、许可证扫描或法律审查。

## 当前基线

| 项 | 当前身份 |
|---|---|
| XDuckDB 供应链人工核对基线 | `main@82cec68ecef6d3be9b6b829a154fc31ed6edb197`（历史审计基线） |
| XDuckDB 当前远端 HEAD | `main@5fea76e8d37a4fb4e38968c82908790043399671`（`docs: close Run85 artifact evidence`；R350/R363 读回本地 `HEAD`、`origin/main` 与真实远端 `refs/heads/main` 一致。该提交相对 `b69d2d2` 只修改仓内 Markdown；相对 `93faf62`，不修改 `Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`.github/workflows`、`deploy/` 或 `tests`。它触发 Run87 [`48654970227`](https://github.com/enjay-s/XDuckDB/actions/runs/48654970227)，R363 在 2026-12-11 06:24 CST 确认整 Run `Success`，`supply-chain`、`java-reference`、`test`、`native-compose` 四 Job 均成功。三件 Artifact ID `16460450711`、`16461348987`、`16462182032` 的 ZIP SHA256 分别为 `078193e74a0907a4a5107bd8cc4f10bb2ce06e6ebb606e65725e935f32d70241`、`cd0511482adc6510c4b55d2e98c7b0516eb2470f56abec03b8fa4fde62269766`、`d8faddd13bb5a3e8433bbbcbf6903c205d8aaf59c2cb2416f0ad18ee970ec15b`，均匹配 Run 页面 digest、`unzip -t` PASS 且包内合同复算通过。主 Artifact identity 绑定 `5fea76e`、`worker_source_dirty=false`。Docker client `20.10.24` 存在但 daemon 仍不可连接；R322 下载的 `syft v1.57.2`、`grype v0.104.1` 与 Grype DB `v6.1.10` 可用但不能扫描最终镜像。当前 HEAD 的公开 CI 与三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`；最终镜像 SBOM/Grype 仍为 `BLOCKED_ENV/NOT_RUN`，企业生产供应链和跨主机验收仍为 `PARTIAL`。工作区证据路径为 `test/detail/duckworker/2026-12-11-r363-run87-main-artifact-closeout/summary.md`） |
| Run83 reference Artifact | ID `16452705029`；ZIP SHA256 `424638d1a94c573038f1212db1538803ba3c085f1c21e25165ca65410953c90b` |
| Run83 main Artifact | ID `16454037636`；ZIP SHA256 `d26e20c7afae06344a4e2d2f985be40a2fc9a345115673637c137102c853f0a0`；包内 `worker_source_dirty=false` |
| Run83 native-compose Artifact | ID `16453751508`；ZIP SHA256 `8d45ea2261e95b155a921584a39f51b63ba644f111d4035d69a5a75c6104136a` |
| 当前镜像扫描环境 | R322 已下载固定 `syft v1.57.2`、`grype v0.104.1` 并确认 Grype DB `v6.1.10` valid；当前 source/build context 扫描 Syft artifacts `87`、Grype matches `0`。默认 Docker daemon、隔离 `dockerd` 与 rootless Docker 路径仍不可用，因此最终镜像 SBOM/Grype 为 `BLOCKED_ENV/NOT_RUN` |
| XDuckDB 前一远端 / Run74 绑定身份 | `main@b4ffd4bf99c1d494c1e51e8606675b16fd7a4a73` |
| XDuckDB 已推送且通过 Run72 三件 Artifact 校验的身份 | `main@5fdd5c63e98159f4d77ad8997d82c049755bfc48` |
| SeaweedFS pin 落地身份 | `main@debdbb36af26c63701809694ecd47d92bb9a8238`，已包含在当前 `b7302c1` 历史中 |
| Trino 协议和测试基线 | `484@e2d50bb733e193607c44be84ad80ce2430ba1d01` |
| DuckDB 子模块 | `v2.0.0@d54cbbe3df17e8e5ce68312f483b4155836112aa` |
| Docker base image | `ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2` |

R361 续查 Run87：R360 后置 Gate 已补跑通过，包含 R360 JSON、checksum、diff-check、4 文档链接检查和
`code/duckdb-worker` 供应链清单测试。Run87 公开页面仍未观察到终态；reference ZIP GET 仍为
HTTP `200` / SHA256 `078193e74a0907a4a5107bd8cc4f10bb2ce06e6ebb606e65725e935f32d70241`，与 R352
已校验内容一致；`trino-484-xduckdb-native-compose.zip` 与 `trino-484-xduckdb-iceberg.zip` 仍为
HTTP `404` HTML，分别为 `acd78cb470fc416dc3a0ac81167928f9f131b767125a9a654c11e35f2675ca55` 和
`25b5ea352b626403a102254f23ed493d20ee7ee4be814e92d51ee6a4a1697c20`。REST API 仍为匿名
rate limit HTTP `403`，本机 `gh` 不是 GitHub CLI。当前供应链与企业门禁仍为 `PARTIAL`，工作区证据路径为
`test/detail/duckworker/2026-12-11-r361-run87-post-r360-gates-and-artifact-probe/summary.md`。

R362 续查 Run87：Artifact ID `16462182032` 的 `trino-484-xduckdb-native-compose` 已可下载并完成内容
闭合，ZIP SHA256 `d8faddd13bb5a3e8433bbbcbf6903c205d8aaf59c2cb2416f0ad18ee970ec15b` 与 Run 页面
digest 一致，`unzip -t` PASS；包内 TPC-H q01-q22 `22/22 PASS`，`397` 个 case 内 Task 全部
`FINISHED`，demo 6 个 Native Task 全 `FINISHED`，写拒绝为 `PERMISSION_DENIED`，双 Worker runtime
指纹一致，8 表 snapshot 回读一致。该结果把当前 HEAD native-compose Artifact 内容层提升为
`PASS_LIMITED_SCOPE`，但不替代主链路 `trino-484-xduckdb-iceberg` Artifact、整 Run 终态或最终镜像
SBOM/Grype；当前供应链与企业门禁仍为 `PARTIAL`。工作区证据路径为
`test/detail/duckworker/2026-12-11-r362-run87-native-compose-artifact-content/summary.md`。

R363 完成 Run87 终态和三件 Artifact 全量闭合：公开 Run 状态为 `Success`，四个 Job 均成功；主链路
Artifact ID `16461348987` 的 ZIP SHA256 `cd0511482adc6510c4b55d2e98c7b0516eb2470f56abec03b8fa4fde62269766`
与页面 digest 一致。主包复算 tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC/S3
Iceberg 差分、TLS、写拒绝和 Worker 恢复合同通过；identity 明确绑定 `5fea76e` 且 dirty=false。
精确 SHA 的公开 CI/Artifact 层改判 `PASS_LIMITED_SCOPE`，最终镜像 SBOM/Grype 与生产供应链验收仍未闭合。工作区证据路径为
`test/detail/duckworker/2026-12-11-r363-run87-main-artifact-closeout/summary.md`。

`82cec68` 是 R56 供应链审计和 SPDX seed 的历史固定基线，不表示当前代码 HEAD。依赖版本、
digest 和漏洞证据可以继续由该清单追踪，但 Run72 的 CI/Artifact 结论只直接绑定
`5fdd5c6`。远端 `b4ffd4b` 相对 `fa8058a` 只更新 `docs/supply-chain.md`、
`docs/compatibility.md` 和 `docs/capability-matrix.md`；R242 已核对未修改 `src/`、`Dockerfile`、
DuckDB gitlink 或 Trino commit。R244 已回读到当前 HEAD 自己的 Run74
[`48604751944`](https://github.com/enjay-s/XDuckDB/actions/runs/48604751944)，该 run 仍在进行中；
目前只闭合 `java-reference` / `trino-484-iceberg-reference` Artifact 的 digest/content
（ID `16434170165`，digest
`sha256:669ee3ad3ed0e489a9bba65e57ee71d36adb713e21c07f0a436c0b409a56ba6f`，ZIP `73717` bytes，
QueryId `20261210_173033_00005_fjreb`，`actual == expected`）。完整 `test` / `native-compose`
和主/native artifact 仍需等 Run74 终态后单独读回；R244 直接探测 Run74 主 / native ZIP 均为
HTTP `404 Not Found`，不能把不同身份或不同 job 层级的证据互相迁移。

R246 已通过 `ls-remote` 读回远端 `refs/heads/main` 也前进到 `e4d594d`，并在公开 Actions 页面发现
Run75 `48606605957`。该提交新增合同注释审计并调整 workflow、4 个 `src/*.hpp` 合同注释、
`CONTRIBUTING.md` 和 `docs/comment-contracts.md`。R247/R248/R249 已下载并校验 Run75 的
`trino-484-iceberg-reference` artifact：ID `16433283345`，digest
`sha256:41ae46e49f55d7f2f18382ec4050dff200644f531d66c10b6db04ecd74f78dea`，ZIP `80314` bytes，
QueryId `20261210_173935_00005_fsw5n`，`actual == expected`。R250/R252 进一步回读 job 页面，确认
Run75 顶层仍为 `In progress`，但 `supply-chain` job 已在步骤 `核对注释 token 审计工具` 失败，
页面 annotation 为 `Process completed with exit code 2.`；`test` 仍停在 `编译`，`native-compose`
仍停在 `从 Dockerfile 构建并验证双 Worker Compose`。R251 在本地同一 `e4d594d` 下执行该步骤的
四条命令，`tests.comment_token_audit_test`、`tests.contract_comment_audit_test`、
`tests/contract_comment_audit.py` 与 `tests/comment_token_audit.py src src` 均 exit `0`，说明 CI
失败未在本地同命令稳定复现。R253 又尝试匿名下载页面提供的失败步骤 log URL，`/logs/4`、
`?raw=true`、`?download=true` 等形式均返回 HTTP `404 Not Found`，公开 HTML 没有 stdout/stderr，
所以具体失败命令仍为 `BLOCKED_LOG`。这些结果不能覆盖 GitHub Actions 的供应链失败事实。
R254 重新按 workflow 原文执行，确认直接根因为命令路径错误：workflow 当时写成
`python3 tests.contract_comment_audit.py`，本地同一 `e4d594d` 工作树稳定 exit `2`；
正确路径 `python3 tests/contract_comment_audit.py` exit `0`。R255 已做最小修复，只把
`.github/workflows/build.yml` 中该命令改为 `python3 tests/contract_comment_audit.py`；本地
四条 supply-chain 注释审计命令、审计脚本 `py_compile`、workflow YAML 解析和 workflow diff-check
均 exit `0`。R256 确认当前工作树还包含 `tests/workflow_command_audit.py` 与
`tests/workflow_command_audit_test.py`，workflow 已引用它们；该 guard 检查直接执行的
`tests/*.py` 路径是否存在，并拒绝 `tests.contract_comment_audit.py` 这类点号文件路径。guard
单测、guard 脚本、完整 `核对注释 token 审计工具` 步骤和 guard `py_compile` 均 exit `0`。这些修复
在 R255/R256 时点尚未提交、推送或触发新 GitHub Actions run；随后已收口为 `4fdf909` 并推送。
`trino-484-xduckdb-iceberg.zip` 与 `trino-484-xduckdb-native-compose.zip` 直接探测均为 HTTP
`404 Not Found`，当前没有绑定 `e4d594d` 的终态 Actions、主/native artifact、SBOM 或漏洞扫描证据。
发布或生产前必须按 `e4d594d` 重新闭合 `supply-chain`、完整 CI、artifact 和供应链门禁。

R257/R258 初始读回真实远端 `refs/heads/main` 已前进到 `4fdf909`，提交标题为
`Fix CI contract audit script path`，并发现 Run76
[`48609912459`](https://github.com/enjay-s/XDuckDB/actions/runs/48609912459)。Run76 当时仍为
`In progress`，但 `supply-chain` 已恢复成功：`核对供应链直接依赖清单` 与
`核对注释 token 审计工具` 均 success；`java-reference` 也 success 并上传
`trino-484-iceberg-reference` artifact。该 artifact ID `16434463561`，页面 digest
`sha256:42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`，下载 ZIP
`78538` bytes，本地 SHA256 与页面 digest 一致；包内查询
`SELECT region, count(*), sum(amount) FROM lake.fixture_1796925366756030004.orders GROUP BY 1 ORDER BY 1`，
`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。`test` 当时停在 `编译`，
`native-compose` 当时停在 `从 Dockerfile 构建并验证双 Worker Compose`，主/native artifact 尚未出现。
R259 再次轮询仍是相同 verified wait 状态：Run76 未失败、未取消、未超时，但主/native artifact 仍未出现。
R260 terminal poll 仍未推进：`test` 继续停在 `编译`，`native-compose` 继续停在
`从 Dockerfile 构建并验证双 Worker Compose`，两个 artifact upload 均未开始。
R261 通过 `nightly.link` 直接探测主/native artifact ZIP 仍为 HTTP `404`，说明主/native artifact
尚未上传或尚不可见。
R262 再次轮询仍是相同 verified wait，主/native artifact 直探仍为 HTTP `404`。
R263 再次轮询仍是相同 verified wait：Run76 未失败、未取消、未超时；`test` job 页面仍停在
`编译`，`native-compose` job 页面仍停在 `从 Dockerfile 构建并验证双 Worker Compose`。主/native
artifact 直探仍为 HTTP `404`（654 / 661 bytes），reference artifact 仍可下载且 ZIP SHA256 为
`42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`。匿名 GitHub REST API 本轮为
HTTP `403` rate limit（`x-ratelimit-remaining: 0`），因此 job/artifact 结构化结论继续以公开
HTML、headers、`nightly.link` 和 SHA256 为准。
R264 再次轮询仍是相同 verified wait：Run76 未失败、未取消、未超时；`test` job 页面仍停在
`编译`，`native-compose` job 页面仍停在 `从 Dockerfile 构建并验证双 Worker Compose`。主/native
artifact 直探仍为 HTTP `404`（654 / 661 bytes），reference artifact 仍可下载且 ZIP SHA256 为
`42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`。
R265 再次轮询仍是相同 verified wait：Run76 未失败、未取消、未超时；`test` job 页面仍停在
`编译`，`native-compose` job 页面仍停在 `从 Dockerfile 构建并验证双 Worker Compose`。主/native
artifact 直探仍为 HTTP `404`（654 / 661 bytes），reference artifact 仍可下载且 ZIP SHA256 为
`42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`。
R266 再次轮询仍是相同 verified wait：Run76 未失败、未取消、未超时；`completed successfully`
仍为 2 个 job，`currently running` 为 5，`data-concluded="true"` 2 处、
`data-concluded="false"` 2 处。`test` job 页面仍停在 `编译`，`native-compose` job 页面仍停在
`从 Dockerfile 构建并验证双 Worker Compose`。主/native artifact 直探仍为 HTTP `404`
（654 / 661 bytes），reference artifact 仍可下载且 ZIP SHA256 为
`42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`。
R267 轮询显示 Run76 有推进但仍未闭合：`test` job 的 `编译` 步骤已为
`data-conclusion="success"`；后续组件测试、TPC-H、REST/S3、SF1、诊断收集与 artifact upload
仍为 `null`。`native-compose` 的 `从 Dockerfile 构建并验证双 Worker Compose` 与 artifact upload
仍为 `null`。主/native artifact 直探仍为 HTTP `404`（654 / 661 bytes），reference artifact
仍可下载且 ZIP SHA256 为 `42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`。
R268 轮询显示 Run76 继续推进但仍未闭合：顶层 Run 页面 `completed successfully` 增至 3，
`data-concluded="true"` 增至 3，`data-concluded="false"` 降至 1；`native-compose` job 页面所有
步骤均为 `success`，包括 `从 Dockerfile 构建并验证双 Worker Compose`、`Run actions/upload-artifact@v4`
和 `Complete job`。Run 页面已列出 `trino-484-xduckdb-native-compose` artifact，ID `16436054540`，
页面 digest `sha256:2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d`；但
`nightly.link` 名称直探仍返回 HTTP `404`（661 bytes），匿名 GitHub artifact ID 直链也 307 后返回
`Not Found` 9 bytes，因此 native artifact 内容尚未完成下载和 digest/content 校验。`test` job 前
11 步已 success，仍在 `REST/S3、HTTPS 交换与 Worker 恢复` / 后续步骤未完成；主链路 artifact
仍未出现。
R269 轮询显示 `test` job 继续推进：`REST/S3、HTTPS 交换与 Worker 恢复` 已为
`data-conclusion="success"`；当前未完成步骤为 `TPC-H Q1–Q22 全数据 Stage 对照`、
`REST/S3 上的 TPC-H SF1`、`收集 SF1 成员就绪诊断` 和 artifact upload。Run76 顶层仍为
`In progress`，`completed successfully` 仍为 3，`data-concluded="false"` 仍为 1。`native-compose`
job 页面仍为全步骤 `success`，但 `trino-484-xduckdb-native-compose.zip` 直探仍返回 HTTP `404`
（661 bytes），尚未完成 ZIP 内容和页面 digest
`sha256:2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d` 的对齐校验。主链路
`trino-484-xduckdb-iceberg` artifact 仍未出现。
R270 轮询显示 `test` job 继续推进：`TPC-H Q1–Q22 全数据 Stage 对照` 已为
`data-conclusion="success"`；当前未完成步骤为 `REST/S3 上的 TPC-H SF1`、
`收集 SF1 成员就绪诊断` 和 artifact upload。Run76 顶层仍为 `In progress`，
`completed successfully` 仍为 3，`data-concluded="false"` 仍为 1。`native-compose` job 页面仍为
全步骤 `success`，但 `trino-484-xduckdb-native-compose.zip` 直探仍返回 HTTP `404`
（661 bytes），尚未完成 ZIP 内容和页面 digest
`sha256:2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d` 的对齐校验。主链路
`trino-484-xduckdb-iceberg` artifact 仍未出现。
R271 轮询相对 R270 没有新步骤推进，但 Run76 仍 live：顶层仍为 `In progress`，
`completed successfully` 仍为 3，`data-concluded="false"` 仍为 1；`test` job 仍已通过
`TPC-H Q1–Q22 全数据 Stage 对照`，但 `REST/S3 上的 TPC-H SF1`、`收集 SF1 成员就绪诊断` 和
artifact upload 仍为 `null`。`native-compose` job 页面仍为全步骤 `success`，但
`trino-484-xduckdb-native-compose.zip` 直探仍返回 HTTP `404`（661 bytes），主链路
`trino-484-xduckdb-iceberg` artifact 仍未出现。
R272 轮询相对 R271 没有新步骤推进，但 Run76 仍 live：顶层仍为 `In progress`，
`completed successfully` 仍为 3，`data-concluded="false"` 仍为 1；`test` job 仍已通过
`TPC-H Q1–Q22 全数据 Stage 对照`，但 `REST/S3 上的 TPC-H SF1`、`收集 SF1 成员就绪诊断` 和
artifact upload 仍为 `null`。`native-compose` job 页面仍为全步骤 `success`，但
`trino-484-xduckdb-native-compose.zip` 直探仍返回 HTTP `404`（661 bytes），主链路
`trino-484-xduckdb-iceberg` artifact 仍未出现。
R273 轮询显示 `test` job 页面已全收尾：`REST/S3 上的 TPC-H SF1`、artifact upload、post steps
与 `Complete job` 均为 `success`；`native-compose` job 页面仍为全步骤 `success`。Run 页面已列出
三件 artifact：reference ID `16434463561` digest
`sha256:42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`，主链路
`trino-484-xduckdb-iceberg` ID `16437519586` digest
`sha256:16a732ecf8c99c89b83859484f5f1916c793a5628a20b437d457ab647c1e485b`，native-compose ID
`16436054540` digest `sha256:2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d`。
但 `nightly.link` 名称直探主/native ZIP 仍返回 HTTP `404`（654 / 661 bytes），因此 artifact
内容下载、digest 对齐和包内内容校验尚未闭合。
R274 专门重试 artifact 内容下载：reference artifact 仍可通过 `nightly.link` 下载并与页面
digest 匹配；但主链路 `trino-484-xduckdb-iceberg.zip` 仍为 HTTP `404` HTML（654 bytes），native
`trino-484-xduckdb-native-compose.zip` 仍为 HTTP `404` HTML（661 bytes）。GitHub suite artifact
ID `16437519586`、`16436054540`、`16434463561` 匿名访问均为 307 后 HTTP `404`，body
`Not Found` 9 bytes。因此当前能证明三件 artifact 在 Run 页面列出并带 digest，但主/native
内容下载与包内校验仍未闭合。
R275 通过 `nightly.link` artifact ID 入口下载并解包三件 ZIP，全部 SHA256 与 Run 页面 digest
一致：主链路 `trino-484-xduckdb-iceberg` ID `16437519586`，ZIP `568683` bytes，SHA256
`16a732ecf8c99c89b83859484f5f1916c793a5628a20b437d457ab647c1e485b`；native-compose ID
`16436054540`，ZIP `257170` bytes，SHA256
`2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d`；reference ID
`16434463561`，ZIP `78538` bytes，SHA256
`42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55`。主链路 artifact 绑定
`worker_source_commit=4fdf909cfbeb292f64536d030976b99df498be18` 且 `worker_source_dirty=false`，
tiny TPC-H `22/22 PASS`、REST/S3 SF1 TPC-H `22/22 PASS`、tiny/SF1 probes 均 `3/3 PASS`、
`query-memory=PASS`、`post-load=PASS`；native-compose artifact 显示 TPC-H `22/22 PASS`、
只读写入拒绝 `PERMISSION_DENIED`、`native-a=0` / `native-b=0` 正常退出；reference artifact
结果与期望一致。部分 native differential 字段没有统一 `status` 键，因此不把这些缺省字段单独
外推为 PASS。
R276 复核 final image SBOM/Grype 环境：当前 `4fdf909` 的最终镜像输入相关路径
`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`Dockerfile`、`.dockerignore` 没有
dirty status 行；本地保留 dirty 为 `CONTRIBUTING.md`、`docs/comment-contracts.md`、
`docs/supply-chain.md` 和未跟踪 `test/`。`syft v1.57.2`、`grype v0.104.1` 与本地 Grype DB
`v6.1.10` 可用且 DB status 为 `valid`；但默认 Docker daemon 不可连接，R237 也已证明专用
daemon 虽可启动但在拉取固定 `ubuntu:24.04@sha256:261d8c...` 基础镜像时连接 Docker Hub 超时。
因此 final image SBOM/Grype 仍为 `BLOCKED_ENV/NOT_RUN`，没有 image digest、image SBOM checksum
或 final-image vulnerability report。
R277 对 R275 三件已解包 artifact payload 做 Syft/Grype 扫描：`extracted-main/`、
`extracted-native/`、`extracted-reference/` 的 Syft package count 均为 `0`，Grype matches 均为
`0`。该结果只证明 Run76 artifact 内部 JSON/JSONL/日志/运行摘要 payload 未识别出可扫描包且无漏洞
命中，不覆盖最终 Docker image、Ubuntu base image、apt 包、完整 Trino server runtime、
SeaweedFS fixture image 或生产部署输入。
发布或生产前必须继续按 `4fdf909` 闭合最终镜像 SBOM/Grype、Trino 484 漏洞治理 / VEX / 安全
owner 接受、许可证归集和生产门禁。

R278 刷新 [机器可读依赖清单](dependency-manifest.json) 的 current verified baseline：保留
`review_baseline.xduckdb_commit=82cec68ecef6d3be9b6b829a154fc31ed6edb197` 作为 R56 供应链人工核对
历史基线，将 `current_verified_baseline` 更新为 Run76 /
`4fdf909cfbeb292f64536d030976b99df498be18`，并记录
`artifact_payload_scan=R277_PASS_LIMITED_SCOPE`、`final_image_sbom_grype=BLOCKED_ENV_NOT_RUN`。
`python3 tests/supply_chain_manifest.py` 已通过，输出 `components=10` 与 manifest SHA256
`95e2f49841a4c8e242c13759bdcaa79c8a5ea4d50e1c41acdc9910c5d741b387`。这只同步机器可读直接依赖清单
的当前基线，不生成完整 SBOM，不替代 final image SBOM/Grype，也不替安全 owner 生成 VEX 或风险接受。

R280 对 Run76 artifact 做行集语义和构建指纹复核：JDBC 与 S3 各 20 个主查询叶节点均满足行多重集
合同，9 个同时顺序一致，11 个仅顺序不同；无 `ORDER BY` 的 LIMIT 只要求 Native 返回行属于 eligible
集合。Worker 恢复查询的 6 个 Task 全部 `FINISHED`。主 CI 与 Native Compose 的 worker/library
SHA256 不同，已确认来自 `build/release` 整树构建与 Dockerfile `build` 单目标构建的路径差异，
不能把两种二进制指纹混为同一 release artifact。该复核不改变供应链未闭合项。

R281 将源码卫生静态扫描刷新到当前 `4fdf909` HEAD：本轮只扫描当前 `HEAD` 树中的 tracked UTF-8
文本 blob，覆盖 tracked entries `157`、文本文件 `156`。private key header、AWS access key id、
GitHub token、Slack token 均为 `0` 命中；泛化 secret/token/access-key assignment 命中 `116`
处 / `28` 文件，按路径复核为 fixture shared-secret、环境变量占位、运行时生成值、Trino/Task split
token、S3 access_key/secret 配置字段或测试输入。本轮不保存疑似 secret 原文。该层只支持
`PASS_LIMITED_SCOPE`，不替代 SAST、CodeQL、GitHub secret scanning、final image SBOM/Grype、依赖
漏洞扫描、许可证审计、生产日志审计或 security owner 风险接受。

R282 将 Run76 的构建身份差异固化为 release artifact 对齐输入：GitHub `test` job 使用
`build/release` 默认整树构建，Worker SHA256 为
`062ded6c505a7909795ddc211df8c1fc4f5772eeb710c0fac68815154487bb99`，DuckDB SHA256 为
`4bbc0b0023c17eb1510e067f215b6a95a8fa089f28c7376fd40b6f39b361dd23`；Dockerfile / `native-compose`
使用 `-DBUILD_TESTING=OFF` 并只构建 `xduckdb-local-worker`，Worker SHA256 为
`d4b35d3f7ee5f2c7005a3d3010b27a6c5d3d52b4a49fdb0d206e95bceb4f3eb1`，DuckDB SHA256 为
`3a85c89bb05686a75dec4faae3aa7f818fabb3751be831e72ccbe1aca8806b1b`，native-compose image ID 为
`sha256:28c146fc1b99055daa670d91910bcabe5fe771cea4182db421ac396e8187f7c1`。该差异不表示源码漂移，
但也不能证明可复现 release；发布前必须选择正式 artifact 身份并补齐受控重建、image digest、
SBOM/Grype 和 owner 接受。

R283 重新绑定当时的 `main` HEAD：远端已从 Run76 绑定的 `4fdf909cfbeb292f64536d030976b99df498be18`
前进到 `1e1b47d71085db2a386602613c7e0a8a9ef45d05`（`docs: record Run76 semantic verification`）。
`4fdf909..1e1b47d` 只改 `CONTRIBUTING.md`、`docs/capability-matrix.md`、
`docs/comment-contracts.md`、`docs/compatibility.md`、`docs/dependency-manifest.json`、
`docs/supply-chain.md`，未改 `src/`、`cmake/`、`CMakeLists.txt`、`Dockerfile`、`deploy/`、`tests/`
或 `.github/workflows/build.yml`。因此 Run76 的 CI / artifact / 构建身份证据仍只绑定 `4fdf909`，
不能迁移为 `1e1b47d` 的 CI PASS；该 HEAD 只关闭文档与清单同步层。

R285 继续读回当前 `main` HEAD：远端又前进到
`ec4ca6ad5e344a3c76bd72bd25959a82a2f7cff0`（`Document Run76 identity rebinding`）。该提交相对
`1e1b47d` 只改 `docs/supply-chain.md`，相对 Run76 绑定的 `4fdf909` 仍未改 `src/`、`cmake/`、
`CMakeLists.txt`、`Dockerfile`、`deploy/`、`tests/` 或 `.github/workflows/build.yml`。GitHub
Actions REST API 当前被匿名 rate limit 阻断；`nightly.link` 的 branch-main reference artifact 仍指向
Run76 `48609912459` / artifact `16434463561`，主链路和 native-compose branch-main 页面均提示
artifact not found for Run76。因此当前没有 `ec4ca6a` 自己的 CI / artifact digest / content 证据，
不能把 Run76 的 PASS 迁移为当前 HEAD 的 CI PASS。

R286 通过公开 GitHub Actions HTML 修正上述发现边界：当前 `ec4ca6a` 已有 Run78
[`48621690321`](https://github.com/enjay-s/XDuckDB/actions/runs/48621690321)，但该 run 仍为
`In progress`。`supply-chain` 与 `java-reference` job 已成功；`test` 仍在进行中，后续 TPC-H、
REST/S3、SF1 与 artifact upload 未完成；`native-compose` 仍在进行中，Dockerfile Compose 与
artifact upload 未完成。当前只可见 reference artifact `trino-484-iceberg-reference`，ID
`16443030084`，digest `sha256:659c687bc6eef515a6f1a6751e514628b80ce686092214dd9ff896df4c3c8ebb`；
主链路 `trino-484-xduckdb-iceberg` 与 native artifact `trino-484-xduckdb-native-compose` 仍为
HTTP 404 / not found。因此当前供应链状态是 `CURRENT_HEAD_RUN78_LIVE_PARTIAL`，不是完整 CI /
artifact PASS；Run76 的 artifact 内容 PASS 仍不能迁移为 `ec4ca6a` 的完整准出。

R287 在 2026-12-11 03:01 CST 直接读回 GitHub Actions HTML：Run77
[`48620352904`](https://github.com/enjay-s/XDuckDB/actions/runs/48620352904) 绑定
`1e1b47d71085db2a386602613c7e0a8a9ef45d05`，Run78
[`48621690321`](https://github.com/enjay-s/XDuckDB/actions/runs/48621690321) 绑定
`ec4ca6ad5e344a3c76bd72bd25959a82a2f7cff0`，两个页面的可见状态均为 `In progress`；Run76
[`48609912459`](https://github.com/enjay-s/XDuckDB/actions/runs/48609912459) 仍为 `Success`。R286
已记录 Run78 的 job 层状态和 reference artifact metadata；R287 保存了 Run77、Run78、Run76 三份页面
HTML、响应头和 JSON 观测。Run77/Run78 终态、完整 Job 结论、主/native Artifact digest 和内容校验
仍未闭合，当前 HEAD 的精确 CI 状态保持 `PARTIAL/RUNNING`。

R288 已把 R287 文档修正提交为
[`b7302c1dbefd8ec4545a07bef096e3e1e06bef48`](https://github.com/enjay-s/XDuckDB/commit/b7302c1dbefd8ec4545a07bef096e3e1e06bef48)
（`Document R287 CI polling boundaries`）。推送读回为 `ec4ca6a..b7302c1 main -> main`，
`ls-remote refs/heads/main` 与本地 `HEAD` 均为 `b7302c1`。该提交只改三个 Markdown 文档，
提交前聚焦 Gate 全部通过。推送后发现 Run79
[`48623722738`](https://github.com/enjay-s/XDuckDB/actions/runs/48623722738) 绑定 `b7302c1`，
R288 保存页面时仍为 `In progress` 且尚未出现 Artifact。Run79 与 Run77/Run78 一样不能继承 Run76 PASS。

R289 继续在 Run79 上下载并校验 reference artifact `trino-484-iceberg-reference`：artifact ID
`16445051864`，ZIP `76101` bytes，SHA256
`c412d8bcdfc60e6d99710fe8e770450dd665765c3c785618a5f093ed1e4763dd`，与页面 digest 一致。包内
`result.json` 的 QueryId 为 `20261210_190530_00005_2j3uk`，查询
`SELECT region, count(*), sum(amount) FROM lake.fixture_1796929526234318815.orders GROUP BY 1 ORDER BY 1`，
`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。这只闭合 Run79 的
`java-reference` / reference artifact digest/content 层；Run79 顶层仍为 `In progress`，`test` 与
`native-compose` 未终态，主链路 artifact `trino-484-xduckdb-iceberg` 与 native artifact
`trino-484-xduckdb-native-compose` 仍为 HTTP 404 / not found。因此当前供应链状态是
`RUN79_REFERENCE_ARTIFACT_PASS_LIMITED_SCOPE`，完整企业级供应链/生产准出仍为 `PARTIAL`。

R290 合并复核 Run77/Run78/Run79 的 Job 页面、Artifact partial 页面和四个 ZIP。Run77 的
`native-compose` artifact `16442838010` 已下载并通过 digest
`sha256:8fa9d3e343fe4a98712baded9e2709a8d2dbc52b2e0d3f5347b6f02fe54c0921`，包内
`cases.jsonl` 为 TPC-H `22/22 PASS`，双 Worker runtime image 同为
`sha256:134eec93a9ae140edfd640310bdbbcd4ec3dd569acbb164f82abaecb54109060`。同一轮还校验
Run77/Run78/Run79 的 reference artifact ZIP，digest 分别为
`7f3678accb7464e4ff07ab1241617959cd2b0dca0133d1e2399f672aa6d8f782`、
`659c687bc6eef515a6f1a6751e514628b80ce686092214dd9ff896df4c3c8ebb` 和
`c412d8bcdfc60e6d99710fe8e770450dd665765c3c785618a5f093ed1e4763dd`。03:11 CST 的 Job 页面显示
Run77 `test` 仍在运行，Run78/Run79 的 `test` 与 native-compose 仍未终态。该证据提升了 Run77
native-compose payload 的内容可信度，但不覆盖最终镜像 SBOM/Grype，也不能把整 Run 状态改为 Success。

R291 再次轮询 Run79，当前仍为 `In progress`，`test` 与 `native-compose` job 仍在 running，主/native
artifact 仍为 HTTP 404，reference artifact SHA256 仍为
`c412d8bcdfc60e6d99710fe8e770450dd665765c3c785618a5f093ed1e4763dd`。同轮对当前 `b7302c1` 执行轻量企业
门禁：11 个 Python unittest、36 个高风险合同注释审计、`src` 对 `src` 注释 token 审计、workflow
command audit、直接依赖 supply-chain manifest、10 个公开 Markdown 链接和相关 diff-check 均 PASS。
该层只能证明当前 HEAD 的静态、文档和供应链轻量门禁，不替代完整 CI、主/native artifact、final image
SBOM/Grype、Trino 484 漏洞治理或生产准出。

R292 在 03:16 CST 继续刷新三个 Run。Run78 的 `native-compose` Job 已全步骤 success，并上传
artifact `trino-484-xduckdb-native-compose` ID `16445322474`；ZIP `257237` bytes，SHA256
`ed1dc9ef756728133eb2d4e11e28a1284997998042747a264aca9e89b8a592db`，与页面 digest 一致。包内
`cases.jsonl` 为 TPC-H `22/22 PASS`，22 个 case 的 Java/Native rows 全部精确相等；`result.json`
记录写拒绝 `PERMISSION_DENIED`、双 Worker 退出码 `0`、Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`，
runtime image 为 `sha256:ba94f794a2d8730aea766b3f99f03df8d72924a9b02c605217d37d9ca36cd05c`，
worker/library SHA256 与 Run77 native artifact 相同。Run77/Run78 的 `test` 已推进到步骤 13
全数据 Stage 对照但未终态，Run79 仍在编译和 Compose 构建。R292 不生成 final image SBOM/Grype，
也不把 Run78 artifact 局部 PASS 外推为整 Run 或 `b7302c1` 的完整供应链准出。

R293 继续读回发现当前真实远端 `refs/heads/main` 已前进到
[`9edfa53e1ff74dfc0fd74762e2aac9b67e31a905`](https://github.com/enjay-s/XDuckDB/commit/9edfa53e1ff74dfc0fd74762e2aac9b67e31a905)
（`Document R292 artifact progress`），公开 Actions main 页面发现 Run80
[`48626674359`](https://github.com/enjay-s/XDuckDB/actions/runs/48626674359) 绑定该 SHA 且仍为
`In progress`。`9edfa53` 只修改 `docs/capability-matrix.md`、`docs/compatibility.md`、
`docs/supply-chain.md` 三份文档，记录 R292 artifact 进展；不修改 `src`、构建、workflow、测试或依赖
清单。Run80 尚无 artifact digest/content 校验证据，不能继承 R292 的 Run78 native artifact PASS，
也不能继承 R289/R291 的 Run79 reference/static 局部 PASS。

R294 继续轮询 Run77–Run80，四个 Run 顶层仍为 `In progress`。Run80 的 `supply-chain` 与
`java-reference` 已 success，`test` 与 `native-compose` 仍未终态。Run80 reference artifact
`trino-484-iceberg-reference` ID `16443094599` 已下载并校验，ZIP `74968` bytes，SHA256
`d39c072b373856dd24a3230fb7b844a86e59db7247f93ec681854d65aa893bcb`，与页面 digest 一致；包内
QueryId `20261210_192019_00005_pxvex`，`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。
Run80 主链路 artifact `trino-484-xduckdb-iceberg` 与 native artifact
`trino-484-xduckdb-native-compose` 仍为 HTTP `404`，因此该层只闭合 Run80 reference artifact
digest/content，不替代完整 CI、主/native artifact、final image SBOM/Grype 或生产准出。

R300/R301 在 2026-12-11 03:39–03:47 CST 复核 Artifact ID 入口和公开 Run 页面。Run80 native-compose
artifact `16449435124` 已通过 ID 下载成功，ZIP `257278` bytes，SHA256
`d00aee843cdf3c8778c3e9f119b738c73e555018965d2dafca88bfb9ea38f288`，与 Run 页面 digest 一致；
包内 `cases.jsonl` 为 `22/22 PASS`，Native QueryId `20261210_193719_00012_cee7r` 的 6 个 Task
均为 `FINISHED`，写拒绝 QueryId `20261210_193728_00031_cee7r` 返回 `PERMISSION_DENIED`，
8 张 TPC-H 表的 fixture/snapshot 一致。该证据闭合 Run80/`9edfa53` 的 native-compose artifact
digest/content 层；Run80 顶层在 03:47 CST 仍为 `In progress`，`test` Job、主链路 artifact、
最终镜像 SBOM/Grype、跨主机和生产验收仍未闭合。R299 的名称直探 404 与 R300 的 ID 下载成功并不
矛盾，前者是名称 bridge 探针结果，后者是 Artifact ID 入口的直接证据。

R301 补齐 Run79 / `b7302c1` 的主链路 artifact `trino-484-xduckdb-iceberg` ID
`16447781711`：ZIP `575113` bytes，SHA256
`3ac5f76bfb358dc58b1a91efb9fb736e321251ba3bca9078f8fcd9fbc40aa6c3`，与页面 digest 一致；包内
tiny TPC-H `22/22 PASS`、SF1 REST TPC-H `22/22 PASS`、post-load q06 `PASS`、并发 `32/32 PASS`，
JDBC/S3 各 8 个差分查询的行多重集 mismatch 均为 0，观察到的 Task 均为 `FINISHED`；query-memory
合同中的 q09 Native 按预期返回 `FAILED / EXCEEDED_GLOBAL_MEMORY_LIMIT`，用于验证内存限制语义，
不是功能 PASS。Run79 顶层已读回 `completed/success`，耗时 `36m 24s`。该层是 Run79 / `b7302c1`
的完整三件 Artifact 内容闭合，不能迁移为后续 HEAD `12a5d60`、`3243074` 或对应 Run81/Run82 的 PASS。

R301 继续发现当前 HEAD `12a5d60` 对应 Run81
[`48631923715`](https://github.com/enjay-s/XDuckDB/actions/runs/48631923715) 正在运行。Run81
reference artifact `trino-484-iceberg-reference` 已可下载，ZIP `75216` bytes，SHA256
`dea03fdcbfdfee56edaade7146c270cd4b2182538a0ec4442e2cf27fd21e63df`，包内 QueryId
`20261210_194646_00005_3y8nu` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。
Run81 主链路 artifact 与 native-compose artifact 仍为 HTTP `404`，所以最新 current HEAD 仍为
`PARTIAL`。

R303 又读回真实远端 `refs/heads/main` 已前进到
[`32430742aff01484e9c17c84992e9757f742956f`](https://github.com/enjay-s/XDuckDB/commit/32430742aff01484e9c17c84992e9757f742956f)
（`Document Run79 terminal artifact closure`），并发现 Run82
[`48633300737`](https://github.com/enjay-s/XDuckDB/actions/runs/48633300737) 仍为 `currently running`。
该提交相对 `12a5d60` 只修改三份文档。Run82 reference artifact 已可下载，ZIP `81845` bytes，
SHA256 `98ded20f525d7464889ac64781bc227d2bae0409c61ff1c15d5fdb9831412b6c`，包内 QueryId
`20261210_195344_00005_awwkj` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。
Run82 主链路 artifact 与 native-compose artifact 仍为 HTTP `404`，所以当前 HEAD 仍为
`PARTIAL`。

R304 继续轮询 Run82，公开 Actions main 页面仍显示 Run82 `currently running`；reference artifact
SHA256 仍为 `98ded20f525d7464889ac64781bc227d2bae0409c61ff1c15d5fdb9831412b6c`，主链路 artifact
与 native-compose artifact 仍为 HTTP `404`。同轮发现历史 Run80 已显示 `completed successfully`。

R306 再次轮询 Run82，公开 Actions main 页面仍显示 Run82 `currently running`；reference artifact
SHA256、QueryId 和 `actual == expected` 结果与 R303/R304 一致，主链路 artifact 与 native-compose
artifact 仍为 HTTP `404`。该 Run 仍是活跃外部 handle，当前 HEAD 仍为 `PARTIAL`。

R307 继续轮询 Run82，公开 Actions main 页面仍显示 Run82 `currently running`，页面 artifact 表仍只列
reference artifact `16449542219`；主链路 artifact 与 native-compose artifact 名称探针仍为 HTTP
`404`。该 Run 仍是活跃外部 handle，当前 HEAD 仍为 `PARTIAL`。

R309 继续轮询 Run82，公开 Run 页面仍处于 `currently running` / `In progress` 语义，Run82 页面本身
未命中 Failure、Cancelled 或 Timed out；Actions main 页面中的 Failure 文案来自更早历史失败 Run，
不是 Run82 失败标记。Run82 reference artifact 仍为 ZIP `81845` bytes，SHA256
`98ded20f525d7464889ac64781bc227d2bae0409c61ff1c15d5fdb9831412b6c`，`unzip -t` 通过，包内
QueryId `20261210_195344_00005_awwkj` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。
Run82 主链路 artifact 与 native-compose artifact 仍为 HTTP `404`；当前 HEAD 仍为 `PARTIAL`。

R310 在 2026-12-11 04:08 CST 重新保存 Run81/Run82 公开页面。Run82 仍只有 reference artifact
`16449542219`，页面状态仍有 5 个 `currently running` 标记，主链路与 native artifact 尚未出现。
Run81 已新增 native-compose artifact `16451044818`，页面 digest 为
`sha256:1c6bd0cbf5c26efc45f713f717aff8b2c45249db09da10bed2623e481c7264bd`；通过 Artifact ID
入口下载的 ZIP SHA256 与页面一致，`unzip -t` 通过。包内 `cases.jsonl` 为 `22/22 PASS`，
`result.json` 记录 Trino 基线 `e2d50bb733e193607c44be84ad80ce2430ba1d01`，双 native Worker 的
image ID 均为 `sha256:8eaca94714ebb4f21369eb09f5285b23faa13a22ab1947917ab0dfa640e978a4`，
Worker SHA256 均为 `d4b35d3f7ee5f2c7005a3d3010b27a6c5d3d52b4a49fdb0d206e95bceb4f3eb1`，
DuckDB library SHA256 均为 `3a85c89bb05686a75dec4faae3aa7f818fabb3751be831e72ccbe1aca8806b1b`；
关键 Native QueryId `20261210_200412_00012_viyd7` 的 6 个 Task 均为 `FINISHED`，写拒绝为
`PERMISSION_DENIED`，8 表快照回读一致。该证据只绑定 Run81 / `12a5d60` 的 native-compose 层，
Run81 主链路 artifact 尚未出现且 Run81 未终态，不能迁移为后续 `3243074` / Run82 或当前
`93faf62` / Run83 的 PASS。

## R320 Run83 三件 Artifact 与整 Run 终态闭合

R320 于 2026-12-11 04:39–04:45 CST 读回 [`93faf623348f821b4d1dfdf011c3d2a5707ed86c`](https://github.com/enjay-s/XDuckDB/commit/93faf623348f821b4d1dfdf011c3d2a5707ed86c) 的 Run83 [`48636879043`](https://github.com/enjay-s/XDuckDB/actions/runs/48636879043)。整 Run 已为 `Success`，`supply-chain`、`java-reference`、`native-compose`、`test` 均成功。R311 至 R319 记录的运行中和部分 Artifact 可见状态属于同一 Run 的过程证据，已由 R320 终态结论取代。

| Artifact | ID | ZIP SHA256 | 闭合内容 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16452705029` | `424638d1a94c573038f1212db1538803ba3c085f1c21e25165ca65410953c90b` | QueryId `20261210_201203_00005_vgavu` 行集一致 |
| `trino-484-xduckdb-iceberg` | `16454037636` | `d26e20c7afae06344a4e2d2f985be40a2fc9a345115673637c137102c853f0a0` | ZIP 完整性、包内身份和主链路矩阵通过 |
| `trino-484-xduckdb-native-compose` | `16453751508` | `8d45ea2261e95b155a921584a39f51b63ba644f111d4035d69a5a75c6104136a` | SF1 TPC-H `22/22 PASS`，关键 6 Task `FINISHED` |

主链路 Artifact 绑定 `worker_source_commit=93faf623348f821b4d1dfdf011c3d2a5707ed86c`、`worker_source_dirty=false`、`checkout_status=[]` 和 Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`。内容覆盖 tiny TPC-H `22/22 PASS` 与 221 个 `FINISHED` Task，SF1 REST TPC-H `22/22 PASS` 与 240 个 `FINISHED` Task，四并发 8 批 `32/32 PASS` 与 350 个 `FINISHED` Task，负载后 Q06、query-memory 余额归零、8 表快照回读、JDBC/S3 差分、窗口、LIMIT、集合运算、Boolean、位置删除、schema/identity partition、TLS 负向、写拒绝和 Worker 掉线恢复。

R320 不可变证据位于根仓 `test/detail/duckworker/2026-12-11-r320-run83-main-artifact-closeout/`，包含 ZIP、终态页面、解压结果、分析脚本、结构化 JSON、摘要和 SHA256SUMS。并行刷新目录 `2026-12-11-r320-run83-live-refresh/` 可交叉引用。

该结论只覆盖 GitHub Actions 托管单宿主机和公开 fixture。最终镜像 SBOM/Grype、跨物理主机、生产 Catalog/HDFS/真实数据、长稳、等资源性能、灰度和回滚仍未闭合，企业级生产准出保持 `PARTIAL`。

R305 复核 Run80 页面：Run80 绑定旧 SHA `9edfa53e1ff74dfc0fd74762e2aac9b67e31a905`，已终态成功并列出
三件 artifact。Reference artifact digest 为
`sha256:d39c072b373856dd24a3230fb7b844a86e59db7247f93ec681854d65aa893bcb`，本轮下载 ZIP 并确认
QueryId `20261210_192019_00005_pxvex` 的 `actual == expected`；native-compose
artifact ID `16449435124` 的内容已在 R300 校验。R308 通过 `nightly.link` Artifact ID 入口补齐主链路
artifact `16448998488`：ZIP SHA256
`3ce55f3634bcc418fcccf215e294e35e05f687fe0c7f7f764c9075aae462d1a9` 与页面 digest 一致，`unzip -t`
通过，包内 `worker_source_commit=9edfa53e1ff74dfc0fd74762e2aac9b67e31a905`、
`worker_source_dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`、内存和 post-load
合同 PASS，JDBC/S3 差分及只读拒绝合同通过。至此 Run80/`9edfa53` 三件 artifact 均完成内容闭合；该
terminal success 不能迁移为后续 `3243074` / Run82 或当前 `93faf62` / Run83 的 PASS。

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
| 容器漏洞扫描 | `BLOCKED_ENV/NOT_RUN` | R237 已尝试对 `main@5fdd5c63e98159f4d77ad8997d82c049755bfc48` 构建最终镜像并执行 Syft/Grype；扫描工具可用，但隔离 `dockerd --bridge=none` 在拉取固定 `ubuntu:24.04@sha256:261d8c...` 基础镜像时连接 Docker Hub 超时，因此未生成 image ID、SBOM 或漏洞扫描结果。R276 在 Run76 绑定的 `4fdf909cfbeb292f64536d030976b99df498be18` 上复核：最终镜像输入相关路径无 dirty status 行，`syft v1.57.2`、`grype v0.104.1` 与 Grype DB `v6.1.10` 可用且 DB valid，但默认 Docker daemon 不可连接，final image 仍无法构建/读取。R298/R321 复核默认 Docker daemon 仍不可连接；R321 时 `syft`/`grype` 不在 `PATH`。R322 已下载固定 `syft v1.57.2`、`grype v0.104.1`，Grype DB `v6.1.10` valid；当前 `ff863ae` 的 source/build context 扫描为 Syft artifacts `87`、Grype matches `0`。但 R322 同时确认默认 Docker daemon、隔离 `dockerd` 与 rootless Docker 路径均不可用，因此仍没有最终 image digest、final image SBOM checksum、final image Grype 结果或分诊。后续需要在 Docker daemon/rootless 构建与基础镜像访问均可用的受控环境中按当前 release candidate SHA 重跑，记录镜像 digest、SBOM checksum、漏洞结果和分诊。 |
| Artifact payload 扫描 | `PASS_LIMITED_SCOPE` | R277 对 Run76/R275 三件已解包 artifact payload 执行 Syft/Grype：`extracted-main/`、`extracted-native/`、`extracted-reference/` 的 Syft package count 均为 `0`，Grype matches 均为 `0`。该项只覆盖 artifact 内部 JSON/JSONL/日志/运行摘要 payload，不覆盖最终镜像、基础镜像、apt 包、完整 Trino server runtime 或生产部署输入。 |
| 依赖漏洞扫描 | `PARTIAL_WITH_FINDINGS` | R61 已用 `grype v0.104.1` 和官方 DB `v6.1.10` 扫描源码目录 Syft SBOM 与本地 CI 依赖 Syft SBOM。源码、SQLite JDBC 和 DuckDB `httpfs` 为 0 命中；Trino server 484 有 310 个 matches（Critical 20 / High 223），SeaweedFS `weed` 4.25 有 135 个 matches（Critical 13 / High 84）。R62 已把 445 个 matches 去重为 207 个唯一 target/package/version/vulnerability/fix 组合；Critical/High 唯一组合 150 个，其中 148 个有 fix version，2 个无 fix version。R65 已只读下载 SeaweedFS 4.57 release asset，并对候选 `weed` 二进制生成 Syft/SPDX/CycloneDX SBOM 与 Grype 复扫；结果为 1 个 Unknown finding，Critical/High/Medium/Low 均为 0。SeaweedFS 4.57 pin 已由 `debdbb3` 提交并进入 Run72 的三件 Artifact 校验；Run72 验证了功能和 Artifact 内容，但最终镜像层 SBOM/Grype 仍未闭合。R238 对固定 Trino 484 runtime 输入补充 security owner 裁决矩阵：`309` matches、`71` 个唯一组合，Critical `20`、High `222`、Medium `65`、Low `2`；主要集中在 Go `stdlib go1.26.5`、`golang.org/x/text`、Jackson、Guava、Jetty、MariaDB driver 和 `commons-lang`。R239 进一步提供 VEX-ready 裁决输入，逐包列出 observed location、可接受解决路径、进入 `not_affected` / `fixed` / `accepted` 前必须补的证据，以及不能用 Run72 功能 PASS 或 CI 路径假设替代的短路判断。Trino server findings 属于 Coordinator/Java Worker 发行包输入，当前拓扑仍依赖 Trino Coordinator，不能判为无关；SeaweedFS `weed` 属于 REST/S3 fixture、CI 和 demo object store，生产是否受影响取决于是否交付或复用该组件。仍需对最终镜像和生产部署输入扫描，并对这些发现做升级、误报/可利用性分诊、安全 owner 接受或 VEX。 |
| 供应链签名和 provenance | `NOT_RUN` | 验证 release asset provenance、cosign/sigstore 或 SLSA provenance；当前只固定 digest，不证明来源签名。 |
| 法律审查 | `NOT_RUN` | 由项目 owner 或法律/合规 owner 对再分发范围做人工确认。 |

## 维护规则

1. 新增源码依赖、镜像、下载二进制、CI 工具或运行时包时，同时更新
   [第三方声明](../THIRD_PARTY_NOTICES.md)、[机器可读依赖清单](dependency-manifest.json) 和
   [SPDX 直接依赖种子清单](direct-dependencies.spdx.json)。
2. 变更版本、URL、digest 或 git ref 时，应先更新验证命令，再更新本文和对应 README 导航。
3. 如果某项依赖只用于 fixture 或 CI，应在用途中明确说明，不把测试依赖误写成生产运行依赖。
4. 发布或生产前仍需按“未闭合的企业供应链门禁”补齐最终镜像 SBOM、漏洞修复分诊、许可证归集和审批证据。

## R238 Trino 484 漏洞治理矩阵

R238 接续 R70 的 Trino server 484 Grype 扫描结果，整理出 package 级安全 owner 裁决矩阵。R244
已复核远端 XDuckDB HEAD 先到 `main@b4ffd4bf99c1d494c1e51e8606675b16fd7a4a73`，R246 又读回远端
HEAD 前进到 `main@e4d594dda5bbfed4a13678211e4bac8e99719ab3`；两者的
`HEAD:docs/dependency-manifest.json` 仍绑定 Trino commit `e2d50bb733e193607c44be84ad80ce2430ba1d01`；
R279 又复核当前 `HEAD`、`origin/main` 与真实远端 `refs/heads/main` 均为
`4fdf909cfbeb292f64536d030976b99df498be18`，且 `docs/dependency-manifest.json` 仍绑定同一 Trino
`484@e2d50bb733e193607c44be84ad80ce2430ba1d01`。R70 扫描对象是这个固定 Trino 484 runtime 输入。
R238/R239 只做治理聚合和 VEX-ready 输入，不升级 Trino、不生成正式 VEX、不声明风险已接受。

| package | version | matches | unique | Critical | High | Medium | Low | 当前决策 |
|---|---|---:|---:|---:|---:|---:|---:|---|
| `stdlib` | `go1.26.5` | 285 | 57 | 20 | 205 | 60 | 0 | 升级 Trino、重建/patch runtime，或由 security owner 给出 VEX/风险接受。 |
| `golang.org/x/text` | `v0.40.0` | 5 | 1 | 0 | 5 | 0 | 0 | fix version `0.41.0`；需升级/patch/VEX/接受。 |
| `jackson-core` | `2.22.2` | 4 | 2 | 0 | 4 | 0 | 0 | fix version `2.22.3`；需升级/patch/VEX/接受。 |
| `jackson-databind` | `2.22.2` | 4 | 2 | 0 | 4 | 0 | 0 | fix version `2.22.3`；需升级/patch/VEX/接受。 |
| `guava` | `33.7.1-jre` | 3 | 1 | 0 | 3 | 0 | 0 | fix version `33.7.2-android`；需升级/patch/VEX/接受。 |
| `jetty-http` | `11.0.26` | 3 | 3 | 0 | 1 | 1 | 1 | 两个 fixed、一个 not-fixed；需暴露面分析和 VEX/接受。 |
| `mariadb-java-client` | `3.5.10` | 4 | 4 | 0 | 0 | 3 | 1 | fix version `3.5.11`；需升级/patch/VEX/接受。 |
| `commons-lang` | `2.6` | 1 | 1 | 0 | 0 | 1 | 0 | not-fixed；需替换、证明不可达或 VEX/接受。 |

证据位于 `test/detail/duckworker/2026-12-11-r238-trino-484-vuln-governance/`。该矩阵让安全 owner
能按包决策，但不闭合企业准出：final image SBOM/Grype 仍为 `BLOCKED_ENV/NOT_RUN`，Trino 484
Critical/High findings 仍未升级、未 VEX、未风险接受。

## R239 Trino 484 VEX-ready 裁决输入

R239 在 R238 的 package rollup 基础上补充 VEX-ready 输入。该输入不生成正式 VEX，也不替
security owner 接受风险；所有组件状态均保持 `under_investigation`。

| component | observed location | 当前状态 | 进入 `not_affected` / `fixed` / `accepted` 前必须补的证据 |
|---|---|---|---|
| `stdlib go1.26.5` | `trino-server-484/bin/{darwin-amd64,darwin-arm64,linux-amd64,linux-arm64,linux-ppc64le}/launcher` | `under_investigation` | final image 是否携带各平台 launcher、生产平台映射、fixed Go 版本或 owner-signed not-affected 分析、复扫结果。 |
| `golang.org/x/text v0.40.0` | 同 launcher | `under_investigation` | launcher rebuild 或 Trino runtime 升级后证明 `x/text >= 0.41.0`，或逐平台 VEX/接受。 |
| `jackson-core/databind 2.22.2` | `plugin/{iceberg,lakehouse}/org.apache.parquet_parquet-jackson-1.18.1.jar` | `under_investigation` | 生产 plugin set、Iceberg/lakehouse 是否启用、Jackson 入口可达性、fixed jar checksum 或 VEX。 |
| `guava 33.7.1-jre` | Iceberg/lakehouse bundled guava 与 `secrets-plugin/keystore-secrets-plugin` | `under_investigation` | secrets plugin 是否发布/启用、Iceberg bundled guava 是否可替换、classpath 排除或 fixed jar 复扫。 |
| `jetty-http 11.0.26` | `plugin/ranger` | `under_investigation` | Ranger plugin 是否发布/启用、classpath 证据、两个 fixed finding 的修复版本和一个 not-fixed finding 的显式 owner 决策。 |
| `mariadb-java-client 3.5.10` | `plugin/mariadb` | `under_investigation` | 生产 catalog / plugin inventory；若存在需升级到 `3.5.11` 或 VEX/接受。 |
| `commons-lang 2.6` | `plugin/ranger` | `under_investigation` | Ranger plugin 是否存在/启用、`ClassUtils.getClass` 长输入路径可达性；not-fixed finding 需要替换、证明不可达或 owner 接受。 |

不能作为裁决捷径：Run72 功能 PASS、artifact digest match、仅凭 XDuckDB Worker 是 C++ 推断 Java/Go
runtime 无关、只知道某插件测试没用到、或在 final image SBOM 缺失时假设 release image 不包含这些
文件。证据位于 `test/detail/duckworker/2026-12-11-r239-trino-484-vex-decision-input/`。

## R66 SeaweedFS 4.57 pin 更新落地

R66 已把 SeaweedFS fixture 从 `4.25` 更新到 `4.57`，覆盖 CI 下载、Java reference
Compose、Native Compose、rollout 默认镜像、dependency manifest、SPDX seed、第三方声明和使用说明。
镜像 pin 使用 Docker registry 读回的 OCI index digest
`sha256:ac75168c58bd25cb9a01ae7e41647373c53a20894ed5696f3aa2d17f12a29e6f`，与既有 4.25
pin 方式保持一致；linux/amd64 子 manifest digest 为
`sha256:565d076faa982b4bf170651ca9431c9d5a55340b557a195c36bb8f0540027580`，仅作为核对信息。
证据位于
`test/detail/duckworker/2026-12-10-r66-seaweedfs-pin-update/`，包含 manifest、summary、registry
readback、diff-stat、4.25 残留扫描和 checksum。

该更新已由 `debdbb36af26c63701809694ecd47d92bb9a8238` 落地，并随 `5fdd5c6` 的 Run72 完成
GitHub Actions、三件 Artifact digest/content 和 Compose 功能校验。企业准出仍缺最终镜像层
SBOM、Grype 复扫和安全 owner 分诊。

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

该结果已随 R66 pin 更新进入当前 `main`，并由 Run72 完成 CI、Compose 和 Artifact 功能校验；
但在最终镜像层 SBOM、Grype 复扫和生产部署扫描闭合前，本页的企业供应链状态仍为
`PARTIAL_WITH_FINDINGS`。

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
| SeaweedFS `weed` | 在“升级 fixture / 替换 fixture / 从生产和发布包排除并接受 demo 风险”中选择一条。 | R66 已选择“升级 fixture”并把直接 pin 更新到 `4.57`；R65 扫描显示 Critical/High/Medium/Low 均为 0，Unknown 为 1。该更新已提交推送并通过 Run72 CI/Compose/Artifact；最终镜像扫描仍未完成。 |

任何输入变更都必须同步更新 workflow、dependency manifest、SPDX seed、第三方声明、本文、README /
SECURITY 导航、Compose 与 runner pin，然后重新生成源码/CI 依赖/最终镜像 SBOM，重新跑 Grype，并跑
匹配风险的 GitHub Actions 与 Artifact digest/content 校验。两个无 fix version 的
SeaweedFS `github.com/hamba/avro/v2 v2.31.0` High findings 需要安全 owner 分诊、VEX 或风险接受。
