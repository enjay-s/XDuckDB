# 企业发布准出清单

本文把 DuckWorker 从“公开 CI 可演示”到“企业生产替换 TrinoWorker”的验收条件拆成独立 Gate。能力说明见[兼容性矩阵](compatibility.md)，协议合同见 [HTTP 接口](api.md)和[架构合同](architecture.md)，部署与回滚见[运维指南](operations.md)，安全漏洞处置见[安全政策](../SECURITY.md)。供应链 SBOM、依赖清单和审计入口由独立 owner 维护，本文只定义准出 Gate，不把尚未进入当前提交的文档作为已发布事实源。

## 当前判定

当前状态是 `PARTIAL_NO_GO`。Run137 / `77605aad25e5a7aec99cb7c8e16ee6eee8ecd7da` 已在 2026-12-12 19:44 CST 冻结公开 HTML，顶层 `Status Success`，总时长 `36m34s`，五个 Job 的 `data-concluded=true` 且均为 `completed successfully`，并由 R632 完成四件 Artifact 的精确 Artifact ID、ZIP SHA256、ZIP 完整性、包内 identity、严格语义复算、final image checksum、Critical/High Grype gate 与全 Artifact 脱敏复扫，结构化结果为 `ERROR_COUNT=0`、`PASS_RUN137_ARTIFACT_SEMANTIC_SCOPE`。`77605aa` 已通过带专用密钥的 `git ls-remote` 读回为远端 `main`，也是当前具备四件 Artifact 严格内容闭合的精确 SHA。Run136 / `b5937be` 保留为相邻严格闭合基线。Run135 / `8d36220`、Run134 / `989d209` 为更早严格闭合基线。Run133 / `b67824f` 已修复 Run132 reference 日志中的 fixture 弱口令。Run132 / `722b3ba` 虽完成语义复算，但日志合同不合格。Run131 / `8855b41` 只作为相邻 Job 成功观测。企业生产替换仍缺少跨物理主机、真实生产 Catalog/HDFS/数据、长稳、等资源性能、安全裁决、平台保护、canary、灰度和回滚演练，因此整体仍为 `PARTIAL_NO_GO`。

R573/R575/R576/R577/R578/R579/R580/R582/R583/R584/R585/R586/R587/R589/R600–R608/R611/R621/R622/R624/R628/R629/R630/R631/R632 已用公开 Actions 页面和 Artifact ZIP 读回 Run111–Run137：

GitHub Actions 页面在 2026-12-12 19:44 CST 冻结，Run137 为 `Status Success`，终态页面 SHA256 为 `ea85887776855332bd65cf8bf0a566b6911599ef7b046fd5ea68e5e926452125`，独立 HTML 解析结果见证据目录 `run137-terminal-readback.json`。Run114–Run137 连续 24 次 Job 层 `completed / success`，其中 Run132、Run133、Run134、Run135、Run136、Run137 已完成四件 Artifact 严格内容复算。Run111–Run113 是修复 CI 预创建目录和日志脱敏期间的失败中间提交，失败点均在 `native-compose`；`ebf644a` / Run114 已修复目录冲突并恢复全绿，因此这些红色记录是历史过程，不代表 `77605aa` / Run137 当前状态。

| Run | SHA | 已确认终态或进度 | 证据结论 |
|---|---|---|---|
| Run137 [`48966752706`](https://github.com/enjay-s/XDuckDB/actions/runs/48966752706) | `77605aad25e5a7aec99cb7c8e16ee6eee8ecd7da` | 2026-12-12 19:44 CST 冻结公开 HTML，`Status Success`，总时长 36m34s，五个 Job 的 `data-concluded=true` 且全部成功 | Reference Artifact `16613522569` ZIP SHA256 `c1db86d397c937357721fdb6580e52a34f2a5995f7545bc19a1a17dab842d86e`，QueryId `20261212_110737_00005_xu9tw` 两行相等。Main/test Artifact `16614823520` ZIP SHA256 `1e55e47cde5c8dd7ee9af6ec3493ecb0ff260c7052860eff1c6fcf1088befe48`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16614896267` ZIP SHA256 `0cdbdff2210aa55d46b18261b4e6096e6bdb2f4edf7326828539128b2de5d97a`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。Final Image Artifact `16614491203` ZIP SHA256 `d738e03b1619b151e1b7cce002b0e3df455b1e5a822b1b3c124a09b2b983eacf`，identity 绑定 `77605aa`、`dirty=false`，image ID `sha256:cf405a74…0db8e`，Grype Critical/High 为 0、37 个唯一 CVE。Worker-loss 原查询 `20261212_113453_00040_u54bn` 失败 `TOO_MANY_REQUESTS_FAILED`，恢复 QueryId `20261212_113516_00064_u54bn` 为 `6/6 FINISHED` 且 6 行匹配。结构化复算 `ERROR_COUNT=0`，全 Artifact 脱敏 `PASS`。 |
| Run136 [`48962225504`](https://github.com/enjay-s/XDuckDB/actions/runs/48962225504) | `b5937be8998e5ffc876087bf411fea683fb96cad` | 2026-12-12 18:55 CST 冻结公开 HTML，`Status Success`，总时长 35m20s，五个 Job 的 `data-concluded=true` 且全部成功 | Reference Artifact `16611234650` ZIP SHA256 `c0e2de7ec70288651f96feae767bce547517bde7756407b81bd93d72923397e4`，QueryId `20261212_101742_00005_x87mn` 两行相等。Main/test Artifact `16612787285` ZIP SHA256 `429a65d42027a9f46dad4a9b89841b35979d66c6f0d61853dddb42c89a251da4`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16613115312` ZIP SHA256 `bed083e1389be44d67c02025aafdf451aa64c9c500715c753c5827058f8083e2`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。Final Image Artifact `16611774517` ZIP SHA256 `7805a19cf4daa30fe5fad534b536f3f20d4d360c06fd59c5eced480c3fdf69a4`，identity 绑定 `b5937be`、`dirty=false`，image ID `sha256:27bd89a3…88ab1`，Grype Critical/High 为 0、37 个唯一 CVE。Worker-loss 恢复 QueryId `20261212_104439_00072_853sf` 为 `6/6 FINISHED` 且 6 行匹配。结构化复算 `ERROR_COUNT=0`，全 Artifact 脱敏 `PASS`。 |
| Run135 [`48958274492`](https://github.com/enjay-s/XDuckDB/actions/runs/48958274492) | `8d36220d4da6faddd0f555ae3edf7fa2dda33bab` | 2026-12-12 18:11 CST 独立抓取公开 HTML，`Status Success`，总时长 37m38s，五个 Job 的 `data-concluded=true` 且全部成功 | Reference Artifact `16609763968` ZIP SHA256 `bf937279435c8201bdf35780aa68f831c2543978411a16421dd646c4d58b4eb7`，QueryId `20261212_093414_00005_wvv9p` 两行相等且 `jdbc.password=[REDACTED_SECRET]`。Main/test Artifact `16610977551` ZIP SHA256 `e18bc849cffeee01194f93129e01bfded3297b16bcd00f7ab7d9d01680129f56`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16610782865` ZIP SHA256 `6bb9b6b1a8028a38d8914e5fceb90b49e198aa62790b87688e0ea38fbb0904dc`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。Final Image Artifact `16610812617` ZIP SHA256 `c747d7f0e8eedc4a4130b8c7844d4126156d11338f897b64c30af9d6d74266ee`，identity 绑定 `8d36220`、`dirty=false`，image ID `sha256:874d6c8e…cdd1f`，Grype Critical/High 为 0、37 个唯一 CVE。Worker-loss 恢复 QueryId `20261212_100253_00071_u96v5` 为 `6/6 FINISHED` 且 6 行匹配。结构化复算 `ERROR_COUNT=0`，全 Artifact 脱敏 `PASS`。 |
| Run134 [`48954193513`](https://github.com/enjay-s/XDuckDB/actions/runs/48954193513) | `989d20983d6ee4416db8d4292696b14354f8de07` | 2026-12-12 17:26 CST 读回公开 HTML `Status Success`，总时长 36m58s，五个 Job 全部成功 | Reference Artifact `16607689671` ZIP SHA256 `584c4016e8a51c22b30a14fe0c4672f585facd3c6bcf4ce231dea66306da6dd5`，QueryId `20261212_084915_00005_qa7dv` 两行相等且 `jdbc.password=[REDACTED_SECRET]`。Main/test Artifact `16609642550` ZIP SHA256 `5aa05a02695d7a1e2b239f7250d84b6452b5ba94aeca06d2f5a54a1bcf3f736b`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16608419514` ZIP SHA256 `bb8dd77be29a81768438f680ecf258de4f2ea0b6f2c54f12bb50db57f0cb3e54`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。Final Image Artifact `16608634806` ZIP SHA256 `37e9a903fa9ad7e91e55736c7d4cd847345ce27bdc3f3b2f433e6d000118ca95`，identity 绑定 `989d209`、`dirty=false`，image ID `sha256:a9440e0e…01a88`，Grype Critical/High 为 0、37 个唯一 CVE。结构化复算 `ERROR_COUNT=0`，全 Artifact 脱敏 `PASS`。 |
| Run133 [`48950626786`](https://github.com/enjay-s/XDuckDB/actions/runs/48950626786) | `b67824f85f422d732357dce4ea95f76036482a25` | 2026-12-12 16:38 CST 读回 `completed / success`，五个 Job 全部成功，总时长 29m40s | Reference Artifact `16607041923` ZIP SHA256 `d5dae830a8b3edd08f616a8ac98545f3f971d6359d349f8c0c19a28d6587479a`，QueryId `20261212_080942_00005_t2nb8` 两行相等且 `jdbc.password=[REDACTED_SECRET]`。Main/test Artifact `16607906708` ZIP SHA256 `e28f634c9ddc6f1694e7fe5b87d1bed92b67e703951ee3c4f0f9519a0f2091c4`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16606874724` ZIP SHA256 `f2844e09d0297d2bde8147458be6768852b063f6556a3f68f50f1ee18fd3bb47`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过。Final Image Artifact `16607242872` ZIP SHA256 `484c15f4d60ac8894b16f9f2311bb0633d99a86851f8c8394e1cf1deb02cd848`，identity 绑定 `b67824f`、`dirty=false`，image ID `sha256:17c0ff77…3fa0ba`，Grype Critical/High 为 0、37 个唯一 CVE。结构化复算 `ERROR_COUNT=0`。 |
| Run132 [`48947320421`](https://github.com/enjay-s/XDuckDB/actions/runs/48947320421) | `722b3ba6c051c1a80c0097ed6264442d73c5ed34` | 2026-12-12 16:06 CST 读回 `completed / success`，五个 Job 全部成功 | R624 完成四件 Artifact 严格复算，`ERROR_COUNT=0`。Reference `16605766020`、main/test `16606880346`、native `16605874570`、final image `16606460820`；TPC-H、并发、JDBC/S3、Worker-loss 和 Native Compose 均通过。全 Artifact 脱敏发现 reference `compose.log` 含公开 fixture 弱口令 `jdbc.password=password`，因此该 Run 的语义层 PASS 但日志合同不合格，修复由 Run133 验证。 |
| Run131 [`48945998047`](https://github.com/enjay-s/XDuckDB/actions/runs/48945998047) | `8855b4122fcfd9186d861cff96647a6e76152844` | 2026-12-12 16:40 CST 补读回五个 Job 全部成功，页面列出四件 Artifact | R622 已闭合 reference Artifact 内容，QueryId `20261212_071713_00005_6ggs6` 两行相等。当前补读回的四件 Artifact ID 为 `16604494675`、`16605123129`、`16605936832`、`16605783734`；本轮未下载复算三件非 reference Artifact，因此只记为 Job/页面身份观测。 |
| Run130 [`48942642135`](https://github.com/enjay-s/XDuckDB/actions/runs/48942642135) | `b463f6bc6d24fdd5a3633c81f84ba86cf999319e` | 2026-12-12 15:07 CST 读回 `completed / success`，五个 Job 全部成功，总时长 28m2s | Reference Artifact `16603173285` ZIP SHA256 `1cfdd4222819b0aea2d61d8280e7b1232cd1ce9e4608cff3680293774f9feb7f`，QueryId `20261212_063950_00005_r9aur` 两行相等。Main/test Artifact `16603723525` ZIP SHA256 `c10180614a4114a629293f280d57cca8d6673bdf3feeddf7a278fcb7532b0837`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16604217871` ZIP SHA256 `0f371f1c868edb3741ee46994f000534b316ca8300cf631ee397af89934cd6f9`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过；`result.json.shutdown.exit_codes` 记录 `native-a=0`、`native-b=0`。Final Image Artifact `16604162306` ZIP SHA256 `4296be7bbf7cf7b9ec5f71efb21d21d1db7ac34447f7040944a4503dfa043cdb`，identity 绑定 `b463f6b`、`dirty=false`，image ID `sha256:84dca9e64115f00fb12517403b6629883b3dad93fab0c50be34db3a3f7800fb4`，Grype Critical/High 为 0、唯一漏洞 ID 38。结构化复算 `ERROR_COUNT=0`。 |
| Run129 [`48939207411`](https://github.com/enjay-s/XDuckDB/actions/runs/48939207411) | `b563d4ef6a6de51b887ccf720e535778f2a89d94` | 2026-12-12 14:29:45 CST 读回 `completed / success`，五个 Job 全部成功，总时长 28m24s | Reference Artifact `16600814707` ZIP SHA256 `8a8cda33f7cae9562eee894bc0155340a73787c1efabf72caaa6b89cbc5b4acc`，QueryId `20261212_060137_00005_zyhnj` 两行相等。Main/test Artifact `16602708486` ZIP SHA256 `b5f52a1e7eb84aabfab5f68118ebff35a22a1c3f90dba0d36f14aa43b5718938`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16601988182` ZIP SHA256 `a8335bfa9f7bd1785a194db33932d062bdea1f5acde7cc0a7c92917beef49794`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16602965048` ZIP SHA256 `e8f3c342550b80456928bac07a5aeceef11d73d16037ed6b71bd8a01f8a6e397`，identity 绑定 `b563d4e`、`dirty=false`，image ID `sha256:66bade8a8e297f148f95917a8ad943b9800f35e3672166ddeff2f8c69c71d24a`，Grype Critical/High 为 0、唯一漏洞 ID 38。结构化复算 `ERROR_COUNT=0`。 |
| Run128 [`48936044323`](https://github.com/enjay-s/XDuckDB/actions/runs/48936044323) | `6930ec8cbf0f6a21d3ea28aace9ff251b9cf4a55` | 2026-12-12 13:53:22 CST 读回 `completed / success`，五个 Job 全部成功，总时长 28m31s | Reference Artifact `16599179873` ZIP SHA256 `bacb6a97883402380404caf43ab5d53fb766ec00d46f479e239df0b288fe8dac`，QueryId `20261212_052550_00005_9gd2d` 两行相等。Main/test Artifact `16600344327` ZIP SHA256 `7ff3e1a44d58779d53385a09cf18e8b3ccd3705e277061ca7c4ef6232afe756f`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16600033943` ZIP SHA256 `a2a26830b1998c9d2eeabe2a753806099f84e77dc48287caa62637596fcbc11c`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16601052690` ZIP SHA256 `6728090f718209b046bb7721e863f460fe34b0d86a1bcf6f96ae275861aa8ec4`，identity 绑定 `6930ec8`、`dirty=false`，image ID `sha256:27aecabe1d35a7988b3cd21217f3eeb6cb7ebf3fe25ae1f23d17bd36122ca87a`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run127 [`48932265454`](https://github.com/enjay-s/XDuckDB/actions/runs/48932265454) | `a66cce009087ca71ee4f5f3c6135478a2708953b` | 2026-12-12 13:13:32 CST 读回 `completed / success`，五个 Job 全部成功，总时长 29m37s | Reference Artifact `16598263773` ZIP SHA256 `a3bf695cd8cedc01dfb8ca9b86bf4d8ae470ba204891af1c6c6b148d661b9423`，QueryId `20261212_044432_00005_igftm` 两行相等。Main/test Artifact `16599389217` ZIP SHA256 `46662f24e5a8a440f22f5455f473561fc3481105cf978d59de8a6cc676d7a700`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16599536858` ZIP SHA256 `f82a5102c6126f2847e9911e367416a9fa7c4d8c6a8d8f5c646126bca0afbd23`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16599397115` ZIP SHA256 `dc9e06ed439e83edd33856a40597c3d40d2ac4f781d4797865dada7f16f7e963`，identity 绑定 `a66cce0`、`dirty=false`，image ID `sha256:321834f50e6f65bdbd891336c1e18e839a78555392440c739c476f08187c50e0`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run126 [`48928950985`](https://github.com/enjay-s/XDuckDB/actions/runs/48928950985) | `f8272368cf61ff9bf26e877970f6f7e97fa4c226` | 2026-12-12 12:36:13 CST 读回 `completed / success`，五个 Job 全部成功，总时长 28m29s | Reference Artifact `16597276023` ZIP SHA256 `879b40279ff058eee1c9a164ca5b047e0359c960929316cf1f11f92360470c35`，QueryId `20261212_040851_00005_x494t` 两行相等。Main/test Artifact `16598367654` ZIP SHA256 `615cc7e7f7d37849f575debf978d83cf1e6decc7a24885eafb86aeabe722f100`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16598126515` ZIP SHA256 `a84339e109ec3c1578ceab62ceff558ce7d977b7117297107a6b80729fa4de26`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16596933852` ZIP SHA256 `b0bf733cbd261c47d7059101a62949de4e58825c4930495ef1c10c3800a9ee7b`，identity 绑定 `f827236`、`dirty=false`，image ID `sha256:8845821cf4290ddcfd4a776b27689f983dd4ba82299764dea3097ca2560104f3`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run125 [`48925173772`](https://github.com/enjay-s/XDuckDB/actions/runs/48925173772) | `278d378f5a930b9ad3f1b0f876648d619fcefa99` | 2026-12-12 11:59:18 CST 读回 `completed / success`，五个 Job 全部成功，总时长 31m35s | Reference Artifact `16595745861` ZIP SHA256 `455249a7839888952664bf1782b0cf3362475d95929bfc480d976fe13880d008`，QueryId `20261212_032825_00005_zs3na` 两行相等。Main/test Artifact `16596407845` ZIP SHA256 `1de05cd06ab06050887f8c1de26e7f7905fba77c112f82646c3b9c92e1317598`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16596158300` ZIP SHA256 `61021e8d482eaa18d20d5d0df294dafbb33fce8cbaadcbbd7b264d1eb6b86602`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16596237709` ZIP SHA256 `9b2fd0f2ad0f990892af67d15ad399406e6a3af6ab425bda57aafae1f8869339`，identity 绑定 `278d378`、`dirty=false`，image ID `sha256:c11d73d1db5d98a68c332d1756ae19e0b972cdacce7ab6f40a26631425f933e5`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run124 [`48921507695`](https://github.com/enjay-s/XDuckDB/actions/runs/48921507695) | `cc55fb3f6f5895846fe3826561a84d8f2f7ba299` | 2026-12-12 11:18:30 CST 读回 `completed / success`，五个 Job 全部成功，总时长 28m43s | Reference Artifact `16593941526` ZIP SHA256 `e51828a9de2a3a9a7c8ce48818872f2130e736970f434b6bfc35bc744e167ab1`，QueryId `20261212_025056_00005_a9ruk` 两行相等。Main/test Artifact `16593754527` ZIP SHA256 `26abc1caddd4e56cf0975684716fcfeb35c958da83413d304c3d28e73d1d5fb8`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16594634373` ZIP SHA256 `c61bcc9e4ff499c37438b6b6a285a46428907eb3ef3626c6bce51375defa3634`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16594573178` ZIP SHA256 `6fa2b17919173fd4b3f122aa9cf3220b25dc070bc2b09839c613e44b5b9e376d`，identity 绑定 `cc55fb3`、`dirty=false`，image ID `sha256:e4da71c630dd0b33d7e9a7d18f9b684b2aade0736500713b7619c368c8ba1d8f`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run123 [`48916743878`](https://github.com/enjay-s/XDuckDB/actions/runs/48916743878) | `84aadcb4f0173e36b222474beb7ee254036ee32b` | 2026-12-12 10:37 CST 读回 `completed / success`，五个 Job 全部成功，总时长 34m7s | Reference Artifact `16590873776` ZIP SHA256 `e44dde22206bab7dba88f43a0fbba79e6de7704869728ef2ee4a54f4623d443b`，QueryId `20261212_020423_00005_wr9qb` 两行相等。Main/test Artifact `16593108316` ZIP SHA256 `b179734a84d2e890e6f436711f70f07a422bac422a3cc1aff56858baa3b4bac8`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16591677680` ZIP SHA256 `656c9fba311718fc732839276e6acce78d76e2929832288d338e4fe8f8840f23`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16592716019` ZIP SHA256 `569753487dbdeea3ed7b3b01ccb7561d010c894cf71f5f1f6f5ba26e8baec11a`，identity 绑定 `84aadcb`、`dirty=false`，image ID `sha256:d0e46d8c84512f4ca7eb0deb1abf4fd35a86f05046dee7560a55ec5f91b96d87`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run111 [`48863347914`](https://github.com/enjay-s/XDuckDB/actions/runs/48863347914) | `53a21581558c3f1b01f0d02643b94d84ec1d7717` | `completed / failure`，总时长 29m24s | `test`、`supply-chain`、`java-reference`、`final-image-supply-chain` 成功，`native-compose` Step 4 失败；主 test Artifact `16566231516` 已由 R568 严格复算通过，但不能覆盖失败的 native-compose Job。 |
| Run112 [`48871114052`](https://github.com/enjay-s/XDuckDB/actions/runs/48871114052) | `f72505bbb997c903479bf48ae6a7286a7e62cecf` | `native-compose` Job `150287551486` `completed / failure`，Step 4 exit 1 | 失败 Artifact `16567906107` 的 `run.log` 与页面 digest `sha256:d8453a77c1b092c4260bd545c52cbf3d792ac65a045b8a538e1841b2e2714106` 一致；根因为 `root.mkdir(..., mode=0o700)` 遇到 CI 预创建的 `test/localrun/ci-native-compose`，抛出 `FileExistsError`。 |
| Run113 [`48871614076`](https://github.com/enjay-s/XDuckDB/actions/runs/48871614076) | `48d69ecfb648ce6a01b6a652b45993a3bbab5e08` | `native-compose` Job `150289320741` `completed / failure`，Step 4 exit 1 | 失败 Artifact `16568012263` 的 `run.log` 与页面 digest `sha256:adc325d52f4df8906f8620cab7aabda56eca0d003ce44c8a68d7fefd050f41bf` 一致；仍是同一 `FileExistsError`。 |
| Run114 [`48872444356`](https://github.com/enjay-s/XDuckDB/actions/runs/48872444356) | `ebf644a46ba1f3ad9210dd843b84959e9ec5a076` | 2026-12-12 05:29 CST 读回 `completed / success`，五个 Job `supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 全部成功 | Reference Artifact `16568610375` ZIP SHA256 `e3a696039c010f4bca8d1abcf2901fb590820e0826b3f466204198befcb5a955`，QueryId `20261211_204832_00005_zhc69` 两行相等。Main/test Artifact `16571725445` ZIP SHA256 `9fb3193356909c2432bad8a9458543178e6065aa4e93d96b60212485c70ac837`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16570270441` ZIP SHA256 `5857ae3f9c1018d989dcfc7ca1ba67699edcb05f9641b46b4b12e2292eea3434`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16568274347` ZIP SHA256 `9d1d04703871ed217a4761ca338275d481da8faab326157c77318b4ccb38799d`，identity 绑定 `ebf644a`、`dirty=false`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run115 [`48880131874`](https://github.com/enjay-s/XDuckDB/actions/runs/48880131874) | `7cf1e02c2d132ec3a4c2d9f8f2439b5070073bde` | 2026-12-12 06:07 CST 补读回 `completed / success`，五个 Job 页面均为成功 | 该 Run 的 Job 终态已补证，但本轮未下载并严格复算其四件 Artifact，因此只能作为相邻成功观测，不能替代 Run116 的精确内容闭合。 |
| Run116 [`48880278835`](https://github.com/enjay-s/XDuckDB/actions/runs/48880278835) | `0703bd72327bf4c03520b02f7f99fb64fe78046d` | 2026-12-12 06:01 CST 读回 `completed / success`，五个 Job 全部成功 | Reference Artifact `16572341107` ZIP SHA256 `5099480307a92253895bb7d5e843076a8dfbedefcde71ead9170db8f4cc88e48`，QueryId `20261211_213407_00005_pgg9n` 两行相等。Main/test Artifact `16572892627` ZIP SHA256 `2e0884ae113c058762cc35616c19e014caabd09c91486afe1099d19547297222`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16573586282` ZIP SHA256 `e00f14738ce2c6a1d978628382e3c1e3840fcd025071cf0a087892bec8eb9148`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过，首行脱敏标记为 `[REDACTED_REDACTION_HANDSHAKE]`。Final Image Artifact `16571609878` ZIP SHA256 `2a197253ee36a3508352b8fe32b5ce918fc65cb51abb2747f22ea1d86de30fe8`，identity 绑定 `0703bd7`、`dirty=false`，image ID `sha256:12226ff3b77de14b92d079e50a256ee8ff937f5b37d16376101387a6d1c3ef96`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run117 [`48885980447`](https://github.com/enjay-s/XDuckDB/actions/runs/48885980447) | `1f08aab445be63a7466bca9a0bf8ae8494d9ed58` | 2026-12-12 06:40 CST 读回 `completed / success`，五个 Job 全部成功 | Reference Artifact `16574266944` ZIP SHA256 `4561bf62d13b291e7a0b5d409ac70ac3c0c78c6288ba61d4be71f7d149db6d43`，QueryId `20261211_220912_00005_7phbh` 两行相等。Main/test Artifact `16578180063` ZIP SHA256 `96381c5fb7997e5fbf93a741ffffe79469bae993fa3246991629702360290bed`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16575214636` ZIP SHA256 `af0e149b27591036822045e6bef3721afc7ca9bf78567dc8dd73256635e722b7`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过，首行脱敏标记为 `[REDACTED_REDACTION_HANDSHAKE]`。Final Image Artifact `16573999788` ZIP SHA256 `fd23299eff6cf1cdc7bdc6d50a2d1b5e850de825842f5c1c1d0f7057b7a9c289`，identity 绑定 `1f08aab`、`dirty=false`，image ID `sha256:0350d65efb95bea477d639ada57c0519eb182c7c4157d3af8af5e214d53e7f02`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run122 [`48912773663`](https://github.com/enjay-s/XDuckDB/actions/runs/48912773663) | `b6a60de3edb7a94d2ea6ee5b37605cc50c13fc14` | 2026-12-12 09:54 CST 读回 `completed / success`，五个 Job 全部成功，总时长 27m1s | Reference Artifact `16590270309` ZIP SHA256 `637d0ae99799c50e0fc7b8cb7da922ae3c810bbf3cf5c41d3dda9e256019ca0c`，QueryId `20261212_012727_00005_9mpmp` 两行相等。Main/test Artifact `16591275134` ZIP SHA256 `83f728048128d35d8c4d7cc72aed1ad78a7ebf2afe6fd583cbddbdbe81cba928`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16590237593` ZIP SHA256 `9d307c017c66f4500baeafb20ad1089ec8db15d382fa42c16608b02626d8f9e6`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过。Final Image Artifact `16590489551` ZIP SHA256 `8db7b2a843926030220087de0891539be991264e6dc6ae582fff3e0f9c90f827`，identity 绑定 `b6a60de`、`dirty=false`，image ID `sha256:2ea79cff6c15a61b6ccc7f5082e77d3b456078f2bfe66f84962388c331ef5892`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run121 [`48908533984`](https://github.com/enjay-s/XDuckDB/actions/runs/48908533984) | `370a6db6509db2e4c1518329940495d9139fcaf9` | 2026-12-12 09:18 CST 读回 `completed / success`，五个 Job 全部成功，总时长 28m19s | Reference Artifact `16587841335` ZIP SHA256 `bfa57431b2dc8454df02c3da6c2da407eeb4b8b9520872f4f766d78338528c1c`，QueryId `20261212_005028_00005_b7unu` 两行相等。Main/test Artifact `16588259569` ZIP SHA256 `2dcdc8c3f759d8bf059e0dde451c93d44ab1dbaf30ffbf5f1c69832a09fb748c`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16588168165` ZIP SHA256 `e1f0016afec39e8a760b5bde84bc9cae6d6e533469fb3d88de5e59042332beca`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过，首行脱敏标记为 `[REDACTED_REDACTION_HANDSHAKE]`。Final Image Artifact `16588243675` ZIP SHA256 `ad2ad6a76549f739dcb545f443b00c9b51a090eb1de118e12b433caf878e2e4d`，identity 绑定 `370a6db`、`dirty=false`，image ID `sha256:267c3b3389a3ae5406ebacf47493f3c52cf297d352e62ede17191c7e927ef379`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run120 [`48903148725`](https://github.com/enjay-s/XDuckDB/actions/runs/48903148725) | `f749f6eb0ab19fd0a066215e631124fc48a8c682` | 2026-12-12 08:45 CST 读回 `completed / success`，五个 Job 全部成功，总时长 36m17s | Reference Artifact `16583978645` ZIP SHA256 `e1c72e069ecc5ce0bf5f61ab2b8cbdff3399d3f7c664512fc1bced4f1532a606`，QueryId `20261212_000700_00005_m4in6` 两行相等。Main/test Artifact `16586239204` ZIP SHA256 `cbff0ea29247a833dc28be2709d39fd54f64c9cce12534f44f70a530c63ed430`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16585958012` ZIP SHA256 `9fa602bbe22b3900d9515d456d00ca808dc4155fd89d2307643d103b78b6a613`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过，首行脱敏标记为 `[REDACTED_REDACTION_HANDSHAKE]`。Final Image Artifact `16586601719` ZIP SHA256 `c65a19c3b779f6221c49a54a97460364608531907e0ec036d5d05812faf75df2`，identity 绑定 `f749f6e`、`dirty=false`，image ID `sha256:b7b7d49a3319f39f5df7f2aca6e8edf767a247af92cf3840d0c8871c4330bb16`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run119 [`48897971801`](https://github.com/enjay-s/XDuckDB/actions/runs/48897971801) | `69b36387f3f3d6da6289ace5dcfa609bfbb30ca2` | 2026-12-12 08:01 CST 读回 `completed / success`，五个 Job 全部成功 | Reference Artifact `16581462160` ZIP SHA256 `d1ddce9cc89943bcd1dbeb0aa950fce0e18c3330947744f8c5729f5d2db0f4c8`，QueryId `20261211_232842_00005_d9yck` 两行相等。Main/test Artifact `16584548686` ZIP SHA256 `ab0a8893fcc531f74bf47d721ee11e1d7cf698563d2b0fa53d5b15866215ea18`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16583501137` ZIP SHA256 `a083fb11282706903f9f4bcb27726cfaa529f991a2dd6b3af6e077b9c07c68a0`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过，首行脱敏标记为 `[REDACTED_REDACTION_HANDSHAKE]`。Final Image Artifact `16583970466` ZIP SHA256 `10fb1ba588b7a3be46928ad69d9e9df61768d473d3f31e8b452989594a73d7f5`，identity 绑定 `69b3638`、`dirty=false`，image ID `sha256:be910e5277e105ae4abc3dedf2ecb05ffd223893436a2aa009cf652e98de6fca`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |
| Run118 [`48891914328`](https://github.com/enjay-s/XDuckDB/actions/runs/48891914328) | `9f4465cdfe01342e0694389532d3fdfd59be2d2f` | 2026-12-12 07:22 CST 读回 `completed / success`，五个 Job 全部成功 | Reference Artifact `16578646181` ZIP SHA256 `d230209e80847169c2a1860a7f0d938eaa186d0f73d50f5dab44ba50e9e25ff7`，QueryId `20261211_224647_00005_uqg2x` 两行相等。Main/test Artifact `16581796297` ZIP SHA256 `ca9901b24d9525c203412e2932544f7c49b9a94e070c346bd1b1b543902b4ab5`，tiny/SF1 TPC-H 各 `22/22 PASS`、并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED`。Native Artifact `16579358687` ZIP SHA256 `61987f9cdf338040b9df19bdfd806da3ced996cb6e2df8d049641b3072eb5882`，TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和双 Worker 退出码 0 通过，首行脱敏标记为 `[REDACTED_REDACTION_HANDSHAKE]`。Final Image Artifact `16579613290` ZIP SHA256 `ab762ae547f32076a685feba213bbb47e6b2dc9139f863236e4922183745c528`，identity 绑定 `9f4465c`、`dirty=false`，image ID `sha256:4117975004636de343b00f77d6f22c9f184b24c45aeea6c5d2f4b0dea5847541`，Grype Critical/High 为 0。结构化复算 `ERROR_COUNT=0`。 |

动态密钥脱敏候选已由 `d7a14e0` 实现握手、诊断透传、测试与文档，`7cf1e02` 记录 Run114 closeout，`0703bd7` 刷新 Run115/Run116 推送状态，`1f08aab` 记录 Run117 closeout baseline，`9f4465c` 记录 Run118 closeout，`69b3638` 记录 Run119 closeout，`f749f6e` 记录 Run120 closeout，`370a6db` 记录 Run121 closeout，`b6a60de` 记录 Run122 closeout，`84aadcb` 记录 Run123 closeout，`cc55fb3` 记录 Run124 closeout，`278d378` 记录 Run125 closeout。Run125 已绑定 `278d378` 并完成五 Job、四 Artifact、握手脱敏、日志模式复算和语义复算；Run124 保留为上一精确闭合基线，Run123 保留为更早闭合基线，Run122 保留为更早闭合基线，Run121 保留为更早闭合基线，Run118 保留为更早闭合基线，Run115 已补读回五 Job 成功但未做 Artifact 严格复算，Run114 结论仍只绑定 `ebf644a`，不能迁移到其他 SHA。

Run114 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r573-enterprise-closeout/ci/run114-semantic-recompute.json` 与 `run114-semantic-recompute.txt`，终态页面快照为 `ci/live-0529/run.html`。该证据只绑定 `ebf644a` 和 Run114，不覆盖随后的脱敏候选。

Run116 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r573-enterprise-closeout/ci/run116-semantic-recompute.json` 与 `run116-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run116-artifacts-0602/artifact-verification.json`，终态页面快照为 `ci/run116-terminal-poll/poll-060124.html`。该证据只绑定 `0703bd7` 和 Run116，不覆盖随后产生的文档提交及其新 Run。

Run117 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r573-enterprise-closeout/ci/run117-semantic-recompute.json` 与 `run117-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run117-artifacts-0641/artifact-verification.json`，终态页面快照为 `ci/run117-artifacts-0641/run117-terminal-page.html`，Grype gate 输出为 `ci/run117-grype-gate.txt`，checksum 输出为 `ci/run117-sha256sum-check.txt`。该证据只绑定 `1f08aab` 和 Run117，不覆盖本轮文档更新后产生的新提交及其新 Run。

Run118 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r573-enterprise-closeout/ci/run118-semantic-recompute.json` 与 `run118-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run118-artifacts-0723/artifact-verification.json`，终态页面快照为 `ci/run118-artifacts-0723/run118-terminal-page.html`，Grype gate 输出为 `ci/run118-grype-gate.txt`，checksum 输出为 `ci/run118-sha256sum-check.txt`。该证据只绑定 `9f4465c` 和 Run118，不覆盖本轮文档更新后产生的新提交及其新 Run。

Run119 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r578-run119-continuation/ci/run119-semantic-recompute.json` 与 `run119-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run119-artifacts-0801/artifact-verification.json`，终态页面快照为 `ci/run119-artifacts-0801/run119-terminal-page.html`，Grype gate 输出为 `ci/run119-grype-gate.json`，checksum 输出为 `ci/run119-final-image-checks/sha256sum-check.txt`，日志复扫输出为 `ci/run119-native-log-redaction-scan.txt`。该证据只绑定 `69b3638` 和 Run119；下载校验 JSON 的内部 `run_number` 字段误写为 `118`，但 `run_id=48897971801`、`head_sha=69b3638…`、页面路径和语义复算均唯一指向 Run119，引用时以 Run ID、SHA 和语义 JSON 为准。

Run120 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r579-run120-docs-closeout/ci/run120-semantic-recompute.json` 与 `run120-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run120-artifacts-0847/artifact-verification.json`，终态页面快照为 `ci/run120-artifacts-0847/run120-terminal-page.html`，Grype gate 输出为 `ci/run120-grype-gate.json`，checksum 输出为 `ci/run120-final-image-checks/sha256sum-check.txt`，日志复扫输出为 `ci/run120-native-log-redaction-scan.txt`。该证据只绑定 `f749f6e` 和 Run120。

Run121 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r580-run121-final-head/ci/run121-semantic-recompute.json` 与 `run121-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run121-artifacts-0918/artifact-verification.json`，终态页面快照为 `ci/run121-artifacts-0918/run121-terminal-page.html`，Grype gate 输出为 `ci/run121-grype-gate.json`，checksum 输出为 `ci/run121-final-image-checks/sha256sum-check.txt`，日志复扫输出为 `ci/run121-native-log-redaction-scan.txt`。该证据只绑定 `370a6db` 和 Run121；同一工作树使用 GCC 11 runtime 复跑 CTest，结果 `5/5 PASS`，总耗时 119.22 秒。

Run122 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r582-run122-b6a60de-closeout/ci/run122-semantic-recompute.json` 与 `run122-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/run122-artifacts/artifact-verification.json`，终态页面快照为 `ci/run122-terminal-page.html`，Grype gate 输出为 `ci/run122-grype-gate.json`，checksum 输出为 `ci/run122-final-image-checks/sha256sum-check.txt`，日志复扫输出为 `ci/run122-native-log-redaction-scan.json` 与 `.txt`。该证据只绑定 `b6a60de` 和 Run122；同一工作树复跑 Python unittest `56/56 OK`、六个静态合同审计 PASS，并使用 GCC 11 runtime 复跑 CTest，结果 `5/5 PASS`，总耗时 119.08 秒。

Run123 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r583-run123-84aadcb-docs-closeout/ci/run123-semantic-recompute.json` 与 `run123-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/artifact-verification.json`，终态页面快照为 `ci/run123-terminal-page.html`，Grype gate 输出为 `ci/run123-grype-gate.json`，checksum 输出为 `ci/run123-final-image-checks.txt`，日志复扫输出为 `ci/run123-native-log-redaction-scan.json`。该证据只绑定 `84aadcb` 和 Run123；文档更新前在同一工作树复跑 Python unittest `56/56 OK` 和六个静态合同审计 PASS。R583 发现复制脚本的文本标题和 schema 仍保留 Run109/Run122 标签，已将派生脚本标题、schema 和默认参数校订为 Run123 并重算，语义字段未改变。

Run124 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r584-run124-cc55fb3-docs-closeout/ci/run124-semantic-recompute.json` 与 `run124-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/artifact-verification.json`，终态页面快照为 `ci/run124-terminal-page.html`，Grype gate 输出为 `ci/run124-grype-gate.json`，checksum 输出为 `ci/run124-final-image-checks.txt`，日志复扫输出为 `ci/run124-native-log-redaction-scan.json` 与精确扫描脚本 `ci/scan_redaction_run124.py`。该证据只绑定 `cc55fb3` 和 Run124；在同一工作树复跑 Python unittest `56/56 OK`、静态合同审计 PASS，并使用 GCC 11 runtime 复跑 CTest `5/5 PASS`，总耗时 119.06 秒。R584 已把复算脚本默认 Run 编号校订为 124，语义数据未受标签校订影响。

Run125 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r585-run125-docs-closeout/ci/run125-semantic-recompute.json` 与 `run125-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/artifact-verification.json`，终态页面摘要为 `ci/run125-terminal-summary.json`，Grype gate 输出为 `ci/run125-grype-gate.json`，checksum 输出为 `ci/run125-final-image-checks.txt`，日志复扫输出为 `ci/run125-native-log-redaction-scan.json` 与精确扫描脚本 `ci/scan_redaction_run125.py`。该证据只绑定 `278d378` 和 Run125；在同一工作树复跑 Python unittest `56/56 OK`、文档与注释合同审计 PASS、供应链 manifest PASS，并使用 GCC 11 runtime 复跑 CTest `5/5 PASS`，总耗时 119.08 秒。

Run129 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r611-run129-b563d4e-four-artifact-closeout/ci/run129-semantic-recompute.json` 与 `run129-semantic-recompute.txt`，Artifact 下载校验报告为 `ci/artifact-verification.json`，终态页面快照为 `ci/run129-terminal-page.html`，Grype gate 输出为 `ci/run129-grype-gate.stdout`，checksum 输出为 `ci/run129-final-image-sha256-check.txt`，日志复扫输出为 `ci/run129-native-log-redaction-scan.json`。该证据只绑定 `b563d4e` 和 Run129；R610 已在同一工作树复跑 Python unittest `56/56 OK`、文档与注释合同审计、供应链 manifest PASS，并使用 GCC 11 runtime 复跑 CTest `5/5 PASS`。

Run130 严格复算的结构化证据为根工作区 `test/detail/duckworker/2026-12-12-r621-run130-b463f6b-four-artifact-closeout/summary.md`、`manifest.json`、`ci/run130-semantic-recompute.json`、`ci/run130-semantic-recompute.txt`、`ci/run130-final-image-recompute.json`、`ci/run130-native-compose-recompute.json` 与 `ci/run130-final-image-sha256-check.txt`。该证据只绑定 `b463f6b` 和 Run130；R621 复算退出码为 0，结果为 `ERROR_COUNT=0`、`PASS_RUN130_ARTIFACT_SEMANTIC_SCOPE`。

DuckWorker 已能在冻结的 Trino 484 专用只读集群中承担多数 TPC-H 和 Iceberg v2/Parquet 查询形态，并具备 TaskUpdate、Direct Exchange、Page 编解码、结果缓冲、HTTPS、停机排空和故障分类合同。公开 CI、Artifact、本地 CTest 和差分证据可以证明特定 SHA 在特定测试拓扑中的行为，不能替代生产环境的跨主机、数据规模、长稳、安全和回滚验收。

## Run114 上一精确闭合摘要（R574，2026-12-12）

Run114 是 Run116 之前最近一个完成精确内容闭合的身份 `ebf644a46ba1f3ad9210dd843b84959e9ec5a076`（`Fix precreated compose output directory`）。该身份在 2026-12-12 05:28 CST 与 SSH 读回的 `git@github.com:enjay-s/XDuckDB.git refs/heads/main` 一致。Run114 [`48872444356`](https://github.com/enjay-s/XDuckDB/actions/runs/48872444356) 绑定该 SHA，公开页面终态为 `completed / success`，五个 Job 全部成功。

Run114 四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256 复算和 `unzip -t`：reference `16568610375`、SHA256 `e3a696039c010f4bca8d1abcf2901fb590820e0826b3f466204198befcb5a955`；main/test `16571725445`、SHA256 `9fb3193356909c2432bad8a9458543178e6065aa4e93d96b60212485c70ac837`；native-compose `16570270441`、SHA256 `5857ae3f9c1018d989dcfc7ca1ba67699edcb05f9641b46b4b12e2292eea3434`；final-image supply-chain `16568274347`、SHA256 `9d1d04703871ed217a4761ca338275d481da8faab326157c77318b4ccb38799d`。

Run114 final image identity 为 `sha256:ffed3b319abf4a7c859748452b05d8c1675b434fce7891e1f692527da57cb487`，image tar SHA256 `ed71454f06878873c73e99559908597a9c9306c8dc0713449941102ed82eafc6`。Grype 统计为 Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`，唯一 CVE `38` 个；Critical/High gate 复跑 PASS。S3 Worker-loss 原查询 `20261211_211719_00040_i5unr` 为 `FAILED / TOO_MANY_REQUESTS_FAILED`，移除 `native-a` 后失败耗时 `10.436s`；恢复查询 `20261211_211744_00067_i5unr` 的 `6/6` Task 全部 `FINISHED` 且 6 行结果与期望多重集匹配。

因此 `ebf644a` / Run114 的公开 CI、四件 Artifact 内容层和 final image Critical/High gate 为 `PASS_LIMITED_SCOPE_RUN114_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论保留为 Run116 之前的相邻历史基线，不能迁移给 `7cf1e02`、`0703bd7` 或后续文档提交。企业级整体仍为 `PARTIAL_NO_GO`，未闭合跨物理主机、生产 Catalog/HDFS/真实数据、长稳泄漏、等资源性能、38 个唯一 CVE 的 VEX/修复或风险接受、SPDX `NOASSERTION` 许可证与 provenance 审查、认证读回的 GitHub 平台保护、canary、灰度、回滚演练和生产观测。

## Run130 精确闭合摘要（R621，2026-12-12）

Run130 [`48942642135`](https://github.com/enjay-s/XDuckDB/actions/runs/48942642135) 绑定 `b463f6bc6d24fdd5a3633c81f84ba86cf999319e`，公开 Actions 终态页面读回 `completed / success`，总时长 28m2s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交是 Run129 closeout 文档提交，相对 Run129 闭合身份没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16603173285` | `1cfdd4222819b0aea2d61d8280e7b1232cd1ce9e4608cff3680293774f9feb7f` | QueryId `20261212_063950_00005_r9aur`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16603723525` | `c10180614a4114a629293f280d57cca8d6673bdf3feeddf7a278fcb7532b0837` | `worker_source_commit=b463f6b`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16604217871` | `0f371f1c868edb3741ee46994f000534b316ca8300cf631ee397af89934cd6f9` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`；`result.json.shutdown.exit_codes` 记录 `native-a=0`、`native-b=0`，并由容器 `Stopped/Removed`、查询语义和清理证据共同判定 PASS |
| `trino-484-xduckdb-final-image-supply-chain` | `16604162306` | `4296be7bbf7cf7b9ec5f71efb21d21d1db7ac34447f7040944a4503dfa043cdb` | identity 绑定 `b463f6b`、`dirty=false`，Grype Critical/High `0` |

Run130 final image ID 为 `sha256:84dca9e64115f00fb12517403b6629883b3dad93fab0c50be34db3a3f7800fb4`，image tar SHA256 为 `8beea44ba5fcbe17564dfb04b9c2a60f25fa7bd4f710a5c8d25f39d13a1d3220`。包内七项 checksum 全部 `OK`。JDBC Iceberg 差分 39 组、S3 Iceberg 差分 40 组均为 `0` mismatch，各 138 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。SF1 S3 Worker-loss 原查询 `20261212_070044_00041_czy2w` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.414s`；恢复查询 `20261212_070109_00071_czy2w` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `227171` bytes，精确脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `b463f6b` / Run130 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN130_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮 Run130 closeout 文档提交会产生新 SHA 和 Run131，Run130 结论不能迁移给 Run131。

## Run129 精确闭合摘要（R611，2026-12-12）

Run129 [`48939207411`](https://github.com/enjay-s/XDuckDB/actions/runs/48939207411) 绑定 `b563d4ef6a6de51b887ccf720e535778f2a89d94`，公开 Actions 终态页面读回 `completed / success`，总时长 28m24s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交是 Run128 closeout 文档提交，相对 Run128 闭合身份没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16600814707` | `8a8cda33f7cae9562eee894bc0155340a73787c1efabf72caaa6b89cbc5b4acc` | QueryId `20261212_060137_00005_zyhnj`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16602708486` | `b5f52a1e7eb84aabfab5f68118ebff35a22a1c3f90dba0d36f14aa43b5718938` | `worker_source_commit=b563d4e`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16601988182` | `a8335bfa9f7bd1785a194db33932d062bdea1f5acde7cc0a7c92917beef49794` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16602965048` | `e8f3c342550b80456928bac07a5aeceef11d73d16037ed6b71bd8a01f8a6e397` | identity 绑定 `b563d4e`、`dirty=false`，Grype Critical/High `0` |

Run129 final image ID 为 `sha256:66bade8a8e297f148f95917a8ad943b9800f35e3672166ddeff2f8c69c71d24a`，image tar SHA256 为 `40116670345214e4093a9adf057dc89d58647f48443442a822763e2c0208d8b9`。包内七项 checksum 全部 `OK`。JDBC Iceberg 差分 39 组、S3 Iceberg 差分 40 组均为 `0` mismatch，各 138 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。SF1 S3 Worker-loss 原查询 `20261212_062245_00041_sie2q` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.417s`；恢复查询 `20261212_062310_00070_sie2q` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `223567` bytes，精确脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `b563d4e` / Run129 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN129_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮 Run129 closeout 文档提交会产生新 SHA 和 Run130，Run129 结论不能迁移给 Run130。

## Run128 精确闭合摘要（R608，2026-12-12）

Run128 [`48936044323`](https://github.com/enjay-s/XDuckDB/actions/runs/48936044323) 绑定 `6930ec8cbf0f6a21d3ea28aace9ff251b9cf4a55`，公开 Actions 终态页面读回 `completed / success`，总时长 28m31s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交是 Run127 closeout 文档提交，相对 Run127 闭合身份没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16599179873` | `bacb6a97883402380404caf43ab5d53fb766ec00d46f479e239df0b288fe8dac` | QueryId `20261212_052550_00005_9gd2d`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16600344327` | `7ff3e1a44d58779d53385a09cf18e8b3ccd3705e277061ca7c4ef6232afe756f` | `worker_source_commit=6930ec8`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16600033943` | `a2a26830b1998c9d2eeabe2a753806099f84e77dc48287caa62637596fcbc11c` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16601052690` | `6728090f718209b046bb7721e863f460fe34b0d86a1bcf6f96ae275861aa8ec4` | identity 绑定 `6930ec8`、`dirty=false`，Grype Critical/High `0` |

Run128 final image ID 为 `sha256:27aecabe1d35a7988b3cd21217f3eeb6cb7ebf3fe25ae1f23d17bd36122ca87a`，image tar SHA256 为 `210201abbc85b1102f811d086c48207bb64d2cb91c931c65c3151261a6a45497`。包内七项 checksum 全部 `OK`。JDBC Iceberg 差分 39 组、S3 Iceberg 差分 40 组均为 `0` mismatch，各 138 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。SF1 S3 Worker-loss 原查询 `20261212_054703_00041_7ymdb` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.410s`；恢复查询 `20261212_054727_00069_7ymdb` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `218551` bytes，精确脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `6930ec8` / Run128 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN128_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮 Run128 closeout 文档提交会产生新 SHA 和 Run129，Run128 结论不能迁移给 Run129。

## Run127 精确闭合摘要（R587/R589，2026-12-12）

Run127 [`48932265454`](https://github.com/enjay-s/XDuckDB/actions/runs/48932265454) 绑定 `a66cce009087ca71ee4f5f3c6135478a2708953b`，公开 Actions 终态页面读回 `completed / success`，总时长 29m37s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交相对 Run126 闭合提交只修改 `docs/dependency-manifest.json` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16598263773` | `a3bf695cd8cedc01dfb8ca9b86bf4d8ae470ba204891af1c6c6b148d661b9423` | QueryId `20261212_044432_00005_igftm`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16599389217` | `46662f24e5a8a440f22f5455f473561fc3481105cf978d59de8a6cc676d7a700` | `worker_source_commit=a66cce0`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16599536858` | `f82a5102c6126f2847e9911e367416a9fa7c4d8c6a8d8f5c646126bca0afbd23` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16599397115` | `dc9e06ed439e83edd33856a40597c3d40d2ac4f781d4797865dada7f16f7e963` | identity 绑定 `a66cce0`、`dirty=false`，Grype Critical/High `0` |

Run127 final image ID 为 `sha256:321834f50e6f65bdbd891336c1e18e839a78555392440c739c476f08187c50e0`，image tar SHA256 为 `895d70debe9662702213fc21472d5471f169ada2c21cb5176d2cf323784f1953`。包内七项 checksum 全部 `OK`。SF1 S3 Worker-loss 原查询 `20261212_050635_00041_p53y3` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.407s`；恢复查询 `20261212_050659_00069_p53y3` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `225630` bytes，精确脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `a66cce0` / Run127 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN127_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮 Run127 closeout 文档提交会产生新 SHA 和 Run128，Run127 结论不能迁移给 Run128。

## Run126 精确闭合摘要（R586，2026-12-12）

Run126 [`48928950985`](https://github.com/enjay-s/XDuckDB/actions/runs/48928950985) 绑定 `f8272368cf61ff9bf26e877970f6f7e97fa4c226`，公开 Actions 终态页面读回 `completed / success`，总时长 28m29s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交相对 Run125 闭合提交只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16597276023` | `879b40279ff058eee1c9a164ca5b047e0359c960929316cf1f11f92360470c35` | QueryId `20261212_040851_00005_x494t`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16598367654` | `615cc7e7f7d37849f575debf978d83cf1e6decc7a24885eafb86aeabe722f100` | `worker_source_commit=f827236`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16598126515` | `a84339e109ec3c1578ceab62ceff558ce7d977b7117297107a6b80729fa4de26` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16596933852` | `b0bf733cbd261c47d7059101a62949de4e58825c4930495ef1c10c3800a9ee7b` | identity 绑定 `f827236`、`dirty=false`，Grype Critical/High `0` |

Run126 final image ID 为 `sha256:8845821cf4290ddcfd4a776b27689f983dd4ba82299764dea3097ca2560104f3`，image tar SHA256 为 `a0d65d715d34df03534a16c9771335a29681a68ed00f990978222f67093a5369`。包内七项 checksum 全部 `OK`。SF1 S3 Worker-loss 原查询 `20261212_042958_00041_4s462` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.407s`；恢复查询 `20261212_043023_00070_4s462` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `221709` bytes，精确脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `f827236` / Run126 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN126_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮 Run126 closeout 文档提交会产生新 SHA 和 Run127，Run126 结论不能迁移给 Run127。

## Run125 精确闭合摘要（R585，2026-12-12）

Run125 [`48925173772`](https://github.com/enjay-s/XDuckDB/actions/runs/48925173772) 绑定 `278d378f5a930b9ad3f1b0f876648d619fcefa99`，公开 Actions 终态页面读回 `completed / success`，总时长 31m35s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交相对 Run124 闭合提交只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16595745861` | `455249a7839888952664bf1782b0cf3362475d95929bfc480d976fe13880d008` | QueryId `20261212_032825_00005_zs3na`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16596407845` | `1de05cd06ab06050887f8c1de26e7f7905fba77c112f82646c3b9c92e1317598` | `worker_source_commit=278d378`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16596158300` | `61021e8d482eaa18d20d5d0df294dafbb33fce8cbaadcbbd7b264d1eb6b86602` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16596237709` | `9b2fd0f2ad0f990892af67d15ad399406e6a3af6ab425bda57aafae1f8869339` | identity 绑定 `278d378`、`dirty=false`，Grype Critical/High `0` |

Run125 final image ID 为 `sha256:c11d73d1db5d98a68c332d1756ae19e0b972cdacce7ab6f40a26631425f933e5`，image tar SHA256 为 `81029d96ce4f3ea0555f7541c3d7643e3b75b2e976506e17f78eabccb57aecc9`。包内七项 checksum 全部 `OK`。SF1 S3 Worker-loss 原查询 `20261212_035207_00041_etq7m` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.405s`；恢复查询 `20261212_035230_00068_etq7m` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `225814` bytes，精确脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `278d378` / Run125 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN125_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮文档提交会产生新 SHA 和 Run126，Run125 结论不能迁移给 Run126。

## Run124 精确闭合摘要（R584，2026-12-12）

Run124 [`48921507695`](https://github.com/enjay-s/XDuckDB/actions/runs/48921507695) 绑定 `cc55fb3f6f5895846fe3826561a84d8f2f7ba299`，公开 Actions 终态页面读回 `completed / success`，总时长 28m43s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交相对 Run123 闭合提交只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16593941526` | `e51828a9de2a3a9a7c8ce48818872f2130e736970f434b6bfc35bc744e167ab1` | QueryId `20261212_025056_00005_a9ruk`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16593754527` | `26abc1caddd4e56cf0975684716fcfeb35c958da83413d304c3d28e73d1d5fb8` | `worker_source_commit=cc55fb3`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16594634373` | `c61bcc9e4ff499c37438b6b6a285a46428907eb3ef3626c6bce51375defa3634` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16594573178` | `6fa2b17919173fd4b3f122aa9cf3220b25dc070bc2b09839c613e44b5b9e376d` | identity 绑定 `cc55fb3`、`dirty=false`，Grype Critical/High `0` |

Run124 final image ID 为 `sha256:e4da71c630dd0b33d7e9a7d18f9b684b2aade0736500713b7619c368c8ba1d8f`，image tar SHA256 为 `eb84ca9ba2d930bd43717ae275f6e8245202a7920a64a5a51f6ddae312dc7d78`。包内七项 checksum 全部 `OK`。SF1 S3 Worker-loss 原查询 `20261212_031225_00041_wcz3b` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.407s`；恢复查询 `20261212_031249_00069_wcz3b` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `232050` bytes，精确脱敏扫描为 `PASS`，原始握手前缀、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。初次扫描曾把占位符中的 `REDACTION_HANDSHAKE` 子串误判为原始握手标记，R584 已改为匹配完整原始前缀并复扫通过，该问题属于扫描规则误报而非日志泄漏。

因此 `cc55fb3` / Run124 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN124_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮文档提交会产生新 SHA 和 Run125，Run124 结论不能迁移给 Run125。

## Run123 上一精确闭合摘要（R583，2026-12-12）

Run123 [`48916743878`](https://github.com/enjay-s/XDuckDB/actions/runs/48916743878) 绑定 `84aadcb4f0173e36b222474beb7ee254036ee32b`，公开 Actions 终态页面读回 `completed / success`，总时长 34m7s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交相对 Run122 闭合提交只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合证据 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16590873776` | `e44dde22206bab7dba88f43a0fbba79e6de7704869728ef2ee4a54f4623d443b` | QueryId `20261212_020423_00005_wr9qb`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16593108316` | `b179734a84d2e890e6f436711f70f07a422bac422a3cc1aff56858baa3b4bac8` | `worker_source_commit=84aadcb`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16591677680` | `656c9fba311718fc732839276e6acce78d76e2929832288d338e4fe8f8840f23` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16592716019` | `569753487dbdeea3ed7b3b01ccb7561d010c894cf71f5f1f6f5ba26e8baec11a` | identity 绑定 `84aadcb`、`dirty=false`，Grype Critical/High `0` |

Run123 final image ID 为 `sha256:d0e46d8c84512f4ca7eb0deb1abf4fd35a86f05046dee7560a55ec5f91b96d87`，image tar SHA256 为 `1a65f9b5e87baa30fc40fb1dbe88a8c832da70a0ccead64204c9250e2623f7e5`。包内七项 checksum 全部 `OK`。SF1 S3 Worker-loss 原查询 `20261212_022952_00040_gfdc4` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.423s`；恢复查询 `20261212_023015_00066_gfdc4` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志大小 `221281` bytes，脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `84aadcb` / Run123 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN123_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮文档提交会产生新 SHA 和 Run124，Run123 结论不能迁移给 Run124。

## Run122 精确闭合摘要（R582，2026-12-12）

Run122 [`48912773663`](https://github.com/enjay-s/XDuckDB/actions/runs/48912773663) 绑定 `b6a60de3edb7a94d2ea6ee5b37605cc50c13fc14`，公开 Actions 终态页面读回 `Status Success`，总时长 27m1s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。该提交相对 Run121 闭合提交只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。该段保留为 Run122 历史闭合基线。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16590270309` | `637d0ae99799c50e0fc7b8cb7da922ae3c810bbf3cf5c41d3dda9e256019ca0c` | QueryId `20261212_012727_00005_9mpmp`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16591275134` | `83f728048128d35d8c4d7cc72aed1ad78a7ebf2afe6fd583cbddbdbe81cba928` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16590237593` | `9d307c017c66f4500baeafb20ad1089ec8db15d382fa42c16608b02626d8f9e6` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16590489551` | `8db7b2a843926030220087de0891539be991264e6dc6ae582fff3e0f9c90f827` | identity 绑定 `b6a60de`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一漏洞 ID |

Run122 final image ID 为 `sha256:2ea79cff6c15a61b6ccc7f5082e77d3b456078f2bfe66f84962388c331ef5892`，image tar SHA256 为 `cc6ab4f83cfcc98f4a8746dc93461861a83a1cbe934ba4ecdf9b25497798364f`。包内 checksum 全部 `OK`，容器运行身份为 `uid=65532 gid=65532`，基础系统为 Ubuntu `24.04.5 LTS`。SF1 S3 Worker-loss 原查询 `20261212_014719_00041_qyibz` 按合同失败，错误为 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.405s`；恢复查询 `20261212_014745_00072_qyibz` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志脱敏扫描为 `PASS`，原始握手标记、私钥块、云访问密钥、secret assignment 和 Bearer token 模式均为 `0` 命中。

因此 `b6a60de` / Run122 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN122_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。本轮文档提交会产生新 SHA 和 Run123，Run122 结论不能迁移给 Run123。

## Run121 精确闭合摘要（R580，2026-12-12）

Run121 [`48908533984`](https://github.com/enjay-s/XDuckDB/actions/runs/48908533984) 绑定 `370a6db6509db2e4c1518329940495d9139fcaf9`，公开 Actions 终态页面读回 `Status Success`，总时长 28m19s，五个 Job 全部成功。该提交相对 Run120 闭合提交只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`，没有 `src/`、测试、workflow、Dockerfile 或构建配置变化。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16587841335` | `bfa57431b2dc8454df02c3da6c2da407eeb4b8b9520872f4f766d78338528c1c` | QueryId `20261212_005028_00005_b7unu`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16588259569` | `2dcdc8c3f759d8bf059e0dde451c93d44ab1dbaf30ffbf5f1c69832a09fb748c` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16588168165` | `e1f0016afec39e8a760b5bde84bc9cae6d6e533469fb3d88de5e59042332beca` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16588243675` | `ad2ad6a76549f739dcb545f443b00c9b51a090eb1de118e12b433caf878e2e4d` | identity 绑定 `370a6db`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一漏洞 ID |

Run121 final image ID 为 `sha256:267c3b3389a3ae5406ebacf47493f3c52cf297d352e62ede17191c7e927ef379`，image tar SHA256 为 `4ab6c2a22b979a0789480e4f4e6e8af07b54116b289df8df7f0c08bbd33c7956`。包内 `SHA256SUMS` 全部 `OK`，容器运行身份为 `uid=65532 gid=65532`，基础系统为 Ubuntu `24.04.5 LTS`。SF1 S3 Worker-loss 原查询 `20261212_011134_00041_i9tpp` 按合同失败，失败耗时 `10.437s`；恢复查询 `20261212_011159_00071_i9tpp` 为 `6/6 FINISHED` 且 6 行结果多重集匹配。Native Compose 日志首行为 `[REDACTED_REDACTION_HANDSHAKE]`，敏感模式复扫为 `0` 命中。

因此 `370a6db` / Run121 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN121_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。

## Run120 精确闭合摘要（R579，2026-12-12）

Run120 [`48903148725`](https://github.com/enjay-s/XDuckDB/actions/runs/48903148725) 绑定 `f749f6eb0ab19fd0a066215e631124fc48a8c682`，公开 Actions 终态页面读回 `Status Success`，总时长 36m17s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。四件 Artifact 均按页面 Artifact ID 下载，ZIP SHA256 与 GitHub digest 完全一致，并通过 ZIP 完整性检查。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16583978645` | `e1c72e069ecc5ce0bf5f61ab2b8cbdff3399d3f7c664512fc1bced4f1532a606` | QueryId `20261212_000700_00005_m4in6`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16586239204` | `cbff0ea29247a833dc28be2709d39fd54f64c9cce12534f44f70a530c63ed430` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16585958012` | `9fa602bbe22b3900d9515d456d00ca808dc4155fd89d2307643d103b78b6a613` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16586601719` | `c65a19c3b779f6221c49a54a97460364608531907e0ec036d5d05812faf75df2` | identity 绑定 `f749f6e`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一漏洞 ID |

Run120 final image ID 为 `sha256:b7b7d49a3319f39f5df7f2aca6e8edf767a247af92cf3840d0c8871c4330bb16`，image tar SHA256 为 `34f603c5daf674bd8e12ebeb2a18e8746f009adf7a1c4448df7ca95ca4f10205`。包内 `SHA256SUMS` 对 image inspect、image ID、image tar、runtime fingerprints、identity、SPDX、Grype 全部返回 `OK`。容器运行身份为 `uid=65532 gid=65532`，基础系统为 Ubuntu `24.04.5 LTS`，worker、`libduckdb.so` 和 `httpfs.duckdb_extension` 指纹均已读回。

SF1 S3 Worker-loss 原查询 `20261212_003415_00040_r23u2` 按合同为 `FAILED / TOO_MANY_REQUESTS_FAILED`，移除 `native-a` 后失败耗时 `10.424s`；恢复查询 `20261212_003437_00063_r23u2` 为 `6/6 FINISHED`，6 行结果多重集匹配。TLS 双端点 `native-a`、`native-b` 的负向合同通过。Native Compose `run.log` 首行为 `[REDACTED_REDACTION_HANDSHAKE]`，原始握手标记、私钥块、AWS access key、secret assignment 和 Bearer token 模式复扫均为 `0` 命中。

因此 `f749f6e` / Run120 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN120_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。

## Run119 精确闭合摘要（R578，2026-12-12）

Run119 [`48897971801`](https://github.com/enjay-s/XDuckDB/actions/runs/48897971801) 绑定 `69b36387f3f3d6da6289ace5dcfa609bfbb30ca2`，公开 Actions 终态页面读回顶层成功图标，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。四件 Artifact 均按页面 Artifact ID 下载，ZIP SHA256 与 GitHub digest 完全一致，并通过 ZIP 完整性检查。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16581462160` | `d1ddce9cc89943bcd1dbeb0aa950fce0e18c3330947744f8c5729f5d2db0f4c8` | QueryId `20261211_232842_00005_d9yck`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16584548686` | `ab0a8893fcc531f74bf47d721ee11e1d7cf698563d2b0fa53d5b15866215ea18` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16583501137` | `a083fb11282706903f9f4bcb27726cfaa529f991a2dd6b3af6e077b9c07c68a0` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16583970466` | `10fb1ba588b7a3be46928ad69d9e9df61768d473d3f31e8b452989594a73d7f5` | identity 绑定 `69b3638`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一漏洞 ID |

Run119 final image ID 为 `sha256:be910e5277e105ae4abc3dedf2ecb05ffd223893436a2aa009cf652e98de6fca`，image tar SHA256 为 `b82c93baa6a66d001a8d4bc51c11ce8edc410f0cf0536b4b91c181456fa902fd`。包内 `SHA256SUMS` 对 image inspect、image ID、image tar、runtime fingerprints、identity、SPDX、Grype 全部返回 `OK`。容器运行身份为 `uid=65532 gid=65532`，基础系统为 Ubuntu `24.04.5 LTS`，worker、`libduckdb.so` 和 `httpfs.duckdb_extension` 指纹均已读回。

SF1 S3 Worker-loss 原查询 `20261211_235409_00048_ckjwk` 按合同为 `FAILED / TOO_MANY_REQUESTS_FAILED`，移除 `native-a` 后失败耗时 `10.433s`；恢复查询 `20261211_235433_00074_ckjwk` 为 `6/6 FINISHED`，6 行结果多重集匹配。TLS 双端点 `native-a`、`native-b` 的负向合同通过。Native Compose `run.log` 首行为 `[REDACTED_REDACTION_HANDSHAKE]`，原始握手标记、私钥块、AWS access key、secret assignment 和 Bearer token 模式复扫均为 `0` 命中。

因此 `69b3638` / Run119 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN119_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。

## Run118 精确闭合摘要（R577，2026-12-12）

Run118 [`48891914328`](https://github.com/enjay-s/XDuckDB/actions/runs/48891914328) 绑定 `9f4465cdfe01342e0694389532d3fdfd59be2d2f`，公开 Actions 终态页面读回顶层成功图标，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。四件 Artifact 均按页面 Artifact ID 下载，ZIP SHA256 与 GitHub digest 完全一致，并通过 ZIP 完整性检查。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16578646181` | `d230209e80847169c2a1860a7f0d938eaa186d0f73d50f5dab44ba50e9e25ff7` | QueryId `20261211_224647_00005_uqg2x`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16581796297` | `ca9901b24d9525c203412e2932544f7c49b9a94e070c346bd1b1b543902b4ab5` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16579358687` | `61987f9cdf338040b9df19bdfd806da3ced996cb6e2df8d049641b3072eb5882` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16579613290` | `ab762ae547f32076a685feba213bbb47e6b2dc9139f863236e4922183745c528` | identity 绑定 `9f4465c`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一漏洞 ID |

Run118 final image ID 为 `sha256:4117975004636de343b00f77d6f22c9f184b24c45aeea6c5d2f4b0dea5847541`，image tar SHA256 为 `8d4a7933f1b9f5ec0704526969614e8a00ec42662e16bc75f5a16fe46cfcc2f4`。包内 `SHA256SUMS` 对 image inspect、image ID、image tar、runtime fingerprints、identity、SPDX、Grype 全部返回 `OK`。容器运行身份为 `uid=65532 gid=65532`，基础系统为 Ubuntu `24.04.5 LTS`，worker、`libduckdb.so` 和 `httpfs.duckdb_extension` 指纹均已读回。

SF1 S3 Worker-loss 原查询 `20261211_231420_00040_pbmdh` 按合同为 `FAILED / TOO_MANY_REQUESTS_FAILED`，移除 `native-a` 后失败耗时 `10.437s`；恢复查询 `20261211_231442_00064_pbmdh` 为 `6/6 FINISHED`，6 行结果多重集匹配。TLS 双端点 `native-a`、`native-b` 的负向合同通过。Native Compose `run.log` 首行为 `[REDACTED_REDACTION_HANDSHAKE]`，原始握手标记、私钥块、AWS access key、secret assignment、通用密码赋值和 Bearer token 模式复扫均为 `0` 命中。

因此 `9f4465c` / Run118 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN118_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。

## Run117 精确闭合摘要（R576，2026-12-12）

Run117 [`48885980447`](https://github.com/enjay-s/XDuckDB/actions/runs/48885980447) 绑定 `1f08aab445be63a7466bca9a0bf8ae8494d9ed58`，公开 Actions 列表与终态页面均读回 `completed / success`，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。四件 Artifact 均按页面 Artifact ID 下载，ZIP SHA256 与 GitHub digest 完全一致，并通过 `unzip -t`。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16574266944` | `4561bf62d13b291e7a0b5d409ac70ac3c0c78c6288ba61d4be71f7d149db6d43` | QueryId `20261211_220912_00005_7phbh`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16578180063` | `96381c5fb7997e5fbf93a741ffffe79469bae993fa3246991629702360290bed` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16575214636` | `af0e149b27591036822045e6bef3721afc7ca9bf78567dc8dd73256635e722b7` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16573999788` | `fd23299eff6cf1cdc7bdc6d50a2d1b5e850de825842f5c1c1d0f7057b7a9c289` | identity 绑定 `1f08aab`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一漏洞 ID |

Run117 final image ID 为 `sha256:0350d65efb95bea477d639ada57c0519eb182c7c4157d3af8af5e214d53e7f02`，image tar SHA256 为 `0c78e7b43af54f2542742fd685638c3dd24a15f8f5d15c4cb8ef13a9695fd1da`。包内 `SHA256SUMS` 对 image inspect、image ID、image tar、runtime fingerprints、identity、SPDX、Grype 七项及校验清单本身对应的文件全部返回 `OK`。容器运行身份为 `uid=65532 gid=65532`，基础系统为 Ubuntu `24.04.5 LTS`，worker、`libduckdb.so` 和 `httpfs.duckdb_extension` 指纹均已读回。

SF1 S3 Worker-loss 原查询 `20261211_223258_00041_qu7j5` 按合同为 `FAILED / TOO_MANY_REQUESTS_FAILED`，移除 `native-a` 后失败耗时 `10.426s`；恢复查询 `20261211_223321_00066_qu7j5` 为 `6/6 FINISHED`，6 行结果多重集匹配。TLS 双端点 `native-a`、`native-b` 的负向合同通过。Native Compose `run.log` 首行为 `[REDACTED_REDACTION_HANDSHAKE]`，原始握手标记、私钥块、AWS access key、secret assignment、通用密码赋值和 Bearer token 模式复扫均为 `0` 命中。

因此 `1f08aab` / Run117 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN117_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。

## Run116 上一精确闭合摘要（R575，2026-12-12）

Run116 [`48880278835`](https://github.com/enjay-s/XDuckDB/actions/runs/48880278835) 绑定 `0703bd72327bf4c03520b02f7f99fb64fe78046d`，公开页面在 06:01 CST 读回 `completed / success`，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 全部成功。四件 Artifact 均按页面 Artifact ID 下载，ZIP SHA256 与 GitHub digest 完全一致，并通过 ZIP 完整性检查。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16572341107` | `5099480307a92253895bb7d5e843076a8dfbedefcde71ead9170db8f4cc88e48` | QueryId `20261211_213407_00005_pgg9n`，2 行 actual/expected 多重集相等 |
| `trino-484-xduckdb-iceberg` | `16572892627` | `2e0884ae113c058762cc35616c19e014caabd09c91486afe1099d19547297222` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组、S3 40 组行多重集 `0` mismatch，各 138 个 Task `FINISHED` |
| `trino-484-xduckdb-native-compose` | `16573586282` | `e00f14738ce2c6a1d978628382e3c1e3840fcd025071cf0a087892bec8eb9148` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-final-image-supply-chain` | `16571609878` | `2a197253ee36a3508352b8fe32b5ce918fc65cb51abb2747f22ea1d86de30fe8` | identity 绑定 `0703bd7`、`dirty=false`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`，38 个唯一 CVE |

SF1 S3 Worker-loss 原查询 `20261211_215420_00041_eerrr` 按合同为 `FAILED / TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.416s`；恢复查询 `20261211_215445_00071_eerrr` 为 `6/6 FINISHED`，6 行结果多重集匹配。TLS 双端点的缺认证、不可信 CA、IP SAN 不匹配和明文连接均通过负向合同。动态密钥握手 `run.log` 仅出现 `[REDACTED_REDACTION_HANDSHAKE]`，未出现原始 `@@XDUCKDB_REDACTION_HANDSHAKE_V1@@` 标记。

因此 `0703bd7` / Run116 的精确公开 CI 与四件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN116_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只覆盖 GitHub Actions 单宿主机、公开 fixture、双 Worker Compose、JDBC/SQLite、REST/S3、TLS 负向和 Worker-loss 恢复拓扑；企业生产替换仍为 `PARTIAL_NO_GO`。

上一完整闭合基线是 `193f8b18f910e49c582a1a26fef6286721596859`（`Document Run109 artifact closeout`）。Run110 [`48857052828`](https://github.com/enjay-s/XDuckDB/actions/runs/48857052828) 绑定该 SHA，公开页面终态为 `completed / success`，五个 Job 全部成功。

Run110 四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256 复算和 `unzip -t`：reference `16562175165`、SHA256 `fc13484f5cb5e24498f9d76367d4eb934d3ab592b4adc6ca4c66ee0e83baa24d`；main/test `16563781478`、SHA256 `97c5f2e438286d7ac87a36e5aafec6b67cce2eb6a0abf447e0063da2ed97a65f`；native-compose `16562649879`、SHA256 `c79ef6aa061dff09616c642f810adaaed602f7db1766b561cfa7b9c24716b296`；final-image supply-chain `16561978325`、SHA256 `42a2a529f78a41d5d55a249ad1d3d4fc264ef4c85de0f7adedc70c7fc29d5c52`。

R566 对 Artifact 内容完成严格语义复算，复算结构化结果为 `ERROR_COUNT=0`，总判定为 `PASS_RUN110_ARTIFACT_SEMANTIC_SCOPE`：tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，SF1 四并发八批 `32/32 PASS`，probes `3/3 PASS`，query-memory 与 post-load 均 `PASS`。JDBC 确定性行多重集比较 `39` 组、S3 `40` 组，均为 `0` mismatch；JDBC/S3 各检查 `138` 个 FINISHED Task，各 `3/3` 组无 `ORDER BY` 的 LIMIT 合同按候选子集和行数口径通过。insert、delete、alter、create 均为 `PERMISSION_DENIED`。native-compose TPC-H `22/22 PASS`，8 张 snapshot 表匹配，15 组行多重集比较通过，LIMIT `3/3 PASS`，`native-a` 与 `native-b` 退出码均为 `0`。reference QueryId `20261211_192116_00005_qbhft` 的实际行集与预期行集多重集相等。

Run110 final image identity 为 `sha256:81c01d714f592779742fd3f77446275350c4598f69050d12bab1277ee5545344`，image tar SHA256 `6787f4be95a03fe9bff8928bc9461746f19d4a567165a49564aeb45367ce64f1`。Grype 统计为 Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`，唯一 CVE `38` 个；`tests/final_image_grype_gate.py` 对 Run110 报告复跑退出码为 `0`。S3 Worker-loss 原查询 `20261211_194215_00041_xypxs` 为 `FAILED / TOO_MANY_REQUESTS_FAILED`，移除 `native-a` 后失败耗时 `10.406s`；恢复查询 `20261211_194240_00071_xypxs` 的 `6/6` Task 全部 `FINISHED` 且 6 行结果与期望多重集匹配。

因此 `193f8b1` / Run110 的公开 CI、四件 Artifact 内容层和 final image Critical/High gate 为 `PASS_LIMITED_SCOPE_RUN110_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。企业级整体仍为 `PARTIAL_NO_GO`，未闭合跨物理主机、生产 Catalog/HDFS/真实数据、长稳泄漏、等资源性能、38 个唯一 CVE 的 VEX/修复或风险接受、SPDX `NOASSERTION` 许可证与 provenance 审查、认证读回的 GitHub 平台保护、canary、灰度、回滚演练和生产观测。Run110 的公开可核验证据以 GitHub Actions Run、Artifact ID、ZIP SHA256、包内 identity、R566 结构化复算和本页摘要为准；根工作区证据路径为 `test/detail/duckworker/2026-12-12-r566-run110-artifact-content/summary.md`。

前一已读回并完成精确内容闭合的身份是 `4386c5da7734355ac251404078d480eec9620462`（`Document Run108 artifact closeout`）。Run109 [`48849043155`](https://github.com/enjay-s/XDuckDB/actions/runs/48849043155) 已终态成功，五个 Job 和四件 Artifact 均闭合；R564 复算 `ERROR_COUNT=0`。该结论保留为相邻历史基线，不能迁移给 `193f8b1` / Run110，也不能迁移给本文档随后产生的新提交和新 Run。

前一已读回并完成精确内容闭合的身份是 `c4c7259a5b3ad921f0f84645d2b5f262e43f2618`（`Document Run107 artifact closeout`）。Run108 [`48842484397`](https://github.com/enjay-s/XDuckDB/actions/runs/48842484397) 已终态成功，五个 Job 和四件 Artifact 均闭合；R562 复算 `ERROR_COUNT=0`。该结论保留为相邻历史基线，不能迁移给 `4386c5d` / Run109，也不能迁移给本文档随后产生的新提交和新 Run。

前一已读回并完成精确内容闭合的身份是 `58b63f9f9e403b794917cfd8569ababd7f43cb8c`（`Document Run105 public closeout`）。Run106 [`48823923093`](https://github.com/enjay-s/XDuckDB/actions/runs/48823923093) 已终态成功，五个 Job 和四件 Artifact 均闭合；该结论保留为历史相邻基线，不能迁移给 `c4c7259` / Run108，也不能迁移给本文档随后产生的新提交和新 Run。

前一已读回并完成精确内容闭合的身份是 `38379af4d5b29b9561dfc984adad1bd8b744d87e`（`Document Run104 CI and artifact closeout`）。Run105 [`48809253315`](https://github.com/enjay-s/XDuckDB/actions/runs/48809253315) 已终态成功，五个 Job 和四件 Artifact 均闭合；该结论保留为更早历史相邻基线，不能迁移给 `c4c7259` / Run108。

前一已读回并完成精确内容闭合的身份是 `bad5a143bc2c2b9392263432b1af588d41746a22`（`Harden Grype gate malformed match handling`）。Run104 [`48801911834`](https://github.com/enjay-s/XDuckDB/actions/runs/48801911834) 已终态成功，五个 Job 和四件 Artifact 均闭合；该结论保留为更早历史相邻基线，不能迁移给 `58b63f9` / Run106。

前一已读回并完成精确内容闭合的身份是 `90bc5ab9789ce2657b635197172b89a06a2d4a0f`（`Update final image packages`）。该提交相对 `0832d105ef1aa33df0f1b24f765ef215612cebb5` 只修改 `Dockerfile` 最终运行阶段，在安装运行依赖前执行 `apt-get upgrade -y`，用于刷新 Ubuntu 24.04 final image 运行时包；不修改 `src/`、Trino 协议、查询执行路径或测试输入。Run102 [`48789297298`](https://github.com/enjay-s/XDuckDB/actions/runs/48789297298) 已绑定该 SHA，公开 Run 终态为 `Success`；页面读回 `completed successfully=8`、`currently running=0`、`completed with failure=0`、`cancelled=0`、`timed out=0`。

Run102 四件 Artifact 均通过完整 Artifact ID 下载并复算：final-image supply-chain ID `16525996761`、ZIP SHA256 / digest `c1c6b579402e859f2394130f87f2846d1b0f9ad4acd006d6e2d699e856868717`；reference ID `16524643688`、ZIP SHA256 `b69534fa522f1cf4ee29b5e3a50cf8635b2d3f04f00d0672df879502a1d9ac94`；main/test ID `16527380407`、ZIP SHA256 `481c669c73be50eca8586886df5b42feb4f69f898d9ce633d9cce7e1cdd11f1f`；native-compose ID `16526898139`、ZIP SHA256 `33599f991d465ba3e124c2213ecda15bd40128249ec03bdb47d8d4045050d615`。四个 ZIP 均通过 `unzip -t`；短 Artifact ID 和名称入口可能解析到旧 Run，不能作为 Run102 证据。

R531 闭合 final-image：`worker_source_commit=90bc5ab9789ce2657b635197172b89a06a2d4a0f`、`worker_source_dirty=false`，image tag `xduckdb-final:90bc5ab9789ce2657b635197172b89a06a2d4a0f`，image ID `sha256:bb8e00770a7631c07e1236a53a3e5eab2b430369e37f6091bd1b28be86a3e7c4`，image tar SHA256 `1672ca6dc47a8ae8e7b38b6bee633b2bf053bf0c793c6d570bbf43876ad9d93b`；runtime 为 Ubuntu `24.04.5 LTS`、非 root `65532`，worker SHA256 `d4b35d3f7ee5f2c7005a3d3010b27a6c5d3d52b4a49fdb0d206e95bceb4f3eb1`，libduckdb.so SHA256 `3a85c89bb05686a75dec4faae3aa7f818fabb3751be831e72ccbe1aca8806b1b`，httpfs extension SHA256 `77e6c429aa04f25da7962572f12b19113e0ce46080fa1365ad66017aadcdb68d`。final-image SPDX 记录 packages `95`、files `2400`、relationships `2913`；Grype matches `70`，Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`。Run101 final image 曾有 glibc `CVE-2026-136270` 的 `2` 个 High 命中；Run102 已降为 High `0`，但 Medium/Low 仍需安全 owner/VEX/风险接受。

R531 同时闭合业务 Artifact：tiny TPC-H q01-q22 `22/22 PASS`，REST/S3 SF1 q01-q22 `22/22 PASS`，SF1 concurrent `32/32 PASS`，probes `3/3 PASS`，query-memory `PASS`，post-load q06 `PASS`；native-compose SF1 TPC-H `22/22 PASS`；reference `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。因此 `90bc5ab` / Run102 的公开 CI、四件 Artifact 内容层和 final image High=0 扫描层为 `PASS_LIMITED_SCOPE_RUN102_PUBLIC_CI_FINAL_IMAGE_AND_FOUR_ARTIFACT_CONTENT`；企业级整体仍为 `PARTIAL`。

R531 最终摘要见 `test/detail/duckworker/2026-12-11-r531-run102-final-closeout/summary.md`，前置 live wait 和终端读回证据分别见 `test/detail/duckworker/2026-12-11-r529-run102-live-wait/`、`test/detail/duckworker/2026-12-11-r530-run102-terminal-readback/`。本提交在 `final-image-supply-chain` job 中新增 `tests/final_image_grype_gate.py`，使 final image Grype 报告中任一 Critical/High 命中都会让 CI 失败；`actions/upload-artifact` 仍使用 `if: always()` 保留 SBOM/Grype/identity 诊断产物。该门禁需要随本提交触发下一轮 Run 后单独读回，不能把 Run102 写成已经执行了本提交新增的阻断脚本。

Run101 / `0832d105ef1aa33df0f1b24f765ef215612cebb5` 是新增 final-image supply-chain job 后的相邻基线，final image 扫描曾暴露 glibc High；Run100 / `0340d0dba3f70f505a05681d71600331673a0f11` 是前三件 Artifact 内容闭合基线。历史证据不能迁移给 Run102 之后的新提交。

R447 时点的最近三件 Artifact 全闭合基线是 `abeb8e3316faae184d99a9ce1ff9d55646e03d85`（`Document Run93 artifact closeout`）对应 Run94 [`48718331068`](https://github.com/enjay-s/XDuckDB/actions/runs/48718331068)。当时读回 Run94 四个 Job `supply-chain`、`java-reference`、`native-compose` 和 `test` 均为 `completed successfully`；`test` job `149758286096` 的 step 4–14 与 step 16 成功，失败诊断 step 15 按成功路径 `skipped`。三件 Artifact 均已下载、对齐页面 digest、执行 `unzip -t` 并复算内容，因此 `abeb8e3` / Run94 的公开 CI 与三件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN94_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`。该历史结论不能迁移给 Run95 及之后的提交。

R441 闭合 reference Artifact `trino-484-iceberg-reference` ID `16489765048`，ZIP SHA256 / 页面 digest `6b624c7be0b0684389050d079f08f61ba0aef5b14e9f96175fcf76c730f49f52`，`unzip -t` PASS，QueryId `20261211_050906_00005_eg6et` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R445 闭合 native-compose Artifact `trino-484-xduckdb-native-compose` ID `16489818051`，ZIP SHA256 / 页面 digest `3f0adcdc21911fea8114476f5de86ea57e96e4a03567354fe8abddaf8b308e67`，`unzip -t` PASS；包内 TPC-H SF1 q01–q22 `22/22 PASS`，8 张表 snapshot readback 全匹配，写拒绝返回 `PERMISSION_DENIED`。R447 闭合 main/test Artifact `trino-484-xduckdb-iceberg` ID `16490522251`，ZIP SHA256 / 页面 digest `2d25f4173a40265a25123a4c0a79419cb203c315af45276b3f5d3f07d0826144`，`unzip -t` PASS；包内 `worker_source_commit=abeb8e3316faae184d99a9ce1ff9d55646e03d85`、`worker_source_dirty=false`、Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，并发 `32/32 PASS`，query-memory `PASS` 且结束后两个 Worker 预留内存归零，post-load q06 `PASS`，tiny/SF1 各 `8/8` snapshot readback 匹配。JDBC/S3 差分按行多重集和 LIMIT 子多重集合同通过，覆盖窗口、LIMIT、UNION/聚合、集合运算、Boolean、position delete、schema evolution、identity partitions 和四类只读拒绝；S3 另通过 TLS、网络命名空间、Worker-loss 原失败与恢复查询合同。证据入口为 `test/detail/duckworker/2026-12-11-r447-run94-main-artifact-content/summary.md`。该结论仍不关闭 final image、SBOM/Grype、安全 owner、平台保护、跨主机、生产数据、长稳和 canary 门禁，企业级整体保持 `PARTIAL`。

前一个已推送并完成精确 CI / Artifact 复算的产品身份是 `f0d0de356e636eaa0a05a2b60ef07035aeacd3d1`（`Fix portable workspace evidence references`）。Run93 [`48713677606`](https://github.com/enjay-s/XDuckDB/actions/runs/48713677606) 已绑定该 SHA，公开页面在 R438/R439 读回为 `failed=0`、`completed successfully=7`、`currently running=0`。R424 已闭合 reference Artifact `trino-484-iceberg-reference`，ID `16486309677`，ZIP SHA256 / 页面 digest `ba10d78d0efa78e26e3a6a26eac281f7b4d7b8a7f29804eafad5959b60997a9d`，`unzip -t` PASS，QueryId `20261211_043116_00005_mfekr` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R437 已闭合 native-compose Artifact `trino-484-xduckdb-native-compose`，ID `16487948844`，ZIP SHA256 / 页面 digest `b7ed7785edafd5280a52d282c77a1220e9486c69f7e378c1af2d0a682c5f4c68`，`unzip -t` PASS；包内 TPC-H SF1 q01–q22 为 `22/22 PASS`，递归状态 `FINISHED=779`，8 张表 snapshot readback 全匹配，写拒绝返回 `PERMISSION_DENIED`。R438 已闭合主链路 `trino-484-xduckdb-iceberg` Artifact，ID `16488772903`，ZIP SHA256 / 页面 digest `a67a68da2eb1026985dff9fa2f7bcdf3f2e94e88791df4689c8b3dc54ea4000a`，`unzip -t` PASS；包内 `worker_source_commit=f0d0de356e636eaa0a05a2b60ef07035aeacd3d1`、`worker_source_dirty=false`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，REST/S3 SF1 并发 `32/32 PASS`，query-memory 与 post-load q06 均 `PASS`，JDBC/S3 Iceberg 差分合同均有证据。因此 Run93 / `f0d0de3` 公开 CI 与三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`；企业级整体仍因 final image、SBOM/Grype、安全 owner acceptance、平台保护、跨主机验证和 production canary 未闭合而保持 `PARTIAL`。

R440 另行刷新了当前 `abeb8e3` / Run94 候选的 Dockerfile copied build input staged Syft/Grype 扫描：证据目录名保留历史 `run93` 标签，但实际绑定 `abeb8e3316faae184d99a9ce1ff9d55646e03d85`；staging 只复制 `Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb/` 并排除 DuckDB `.git` 与 `build`，Syft artifacts `85`，Grype matches `0`，exit 均为 `0`，状态 `PASS_LIMITED_SCOPE`。该项仍不能替代 final Docker image SBOM / Grype。

R448 在 Run94 内容层闭合后继续复查 final image 与平台保护 owner：当前 `abeb8e3` 的 Dockerfile / build / workflow / tests 输入选择性 status 和 diff-stat 为空，但 Docker daemon 不可连接，`podman/buildah/nerdctl/skopeo/buildctl/rootlesskit/buildkitd/syft/grype` 不在 PATH；final image build、image / registry digest、SPDX/CycloneDX SBOM、Grype JSON / DB 状态和同一 final image 运行回读仍为 `BLOCKED_ENV/NOT_RUN`。GitHub API core `remaining=0`，repo、branch、branch protection、rulesets 和 workflows 端点均 HTTP `403` / rate-limit message；branch protection、rulesets、required checks、required review、CODEOWNERS review 与 signed commits 仍为 `NOT_VERIFIED`，发布治理继续 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。证据见 `test/detail/duckworker/2026-12-11-r448-run94-final-image-platform-recheck/summary.md`。

R439 在 Run93 内容层闭合后继续复查 final image 与平台保护 owner：当前 `f0d0de3` 的 `Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`.github/workflows/build.yml` 与 `tests/` 未观察到本地 dirty，仅三份仓内 docs 仍 modified；但 Docker daemon 不可连接，buildx default builder 为 `error`，`podman/buildah/nerdctl/skopeo/buildctl/rootlesskit/buildkitd/syft/grype` 不在 PATH。因此 final image build、image / registry digest、SPDX/CycloneDX SBOM、Grype JSON / DB 状态和同一 final image 运行回读仍为 `BLOCKED_ENV/NOT_RUN`。GitHub API core `remaining=0`，repo、branch、branch protection 与 rulesets 端点均 HTTP `403` / rate-limit message；branch protection、rulesets、required checks、required review、CODEOWNERS review 与 signed commits 仍为 `NOT_VERIFIED`，发布治理继续 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。证据见 `test/detail/duckworker/2026-12-11-r439-run93-final-image-platform-recheck/summary.md`。

当前远端和本地 HEAD 已推进到 `1375273622d611b8ed2de9160b954f4ac74a1b14`。R418 复查读回 `HEAD == origin/main == refs/heads/main`，`1375273` 相对 Run91 绑定的 `48b21a7cd6aadb7e4bad211a467ed9092b722736` 只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`；`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`.github/workflows`、`tests`、`README.md`、`CONTRIBUTING.md`、`THIRD_PARTY_NOTICES.md`、`docs/capability-matrix.md` 和 `docs/comment-contracts.md` 的选择性 diff 退出码为 0。Run92 [`48710185085`](https://github.com/enjay-s/XDuckDB/actions/runs/48710185085) 已绑定 `1375273`，R421 读回 `supply-chain` job `149731222884` 已 `failed`，`java-reference` job `149731222478` 已 `completed successfully`；R422 读回 `native-compose` job `149731222920` 已成功并闭合 Artifact ID `16486203433`，ZIP SHA256 `df73afcc08c02cb2ada3b4fa89540800cf3ad4bc0000b28fb1d22226c4955474`，TPC-H SF1 `22/22 PASS`；`test` job `149731222929` 仍 `currently running`，主链路 Artifact 仍未出现。Run 顶层仍 `In progress`，但已不可能作为全绿 CI。R419 已闭合 Run92 reference Artifact `trino-484-iceberg-reference`：ID `16484339683`，ZIP `74705` bytes，SHA256 `62151ddfab210254ebb01dc812cddcd507555e18bbb58f52109c23babdba3bf8` 与页面 digest 一致，`unzip -t` PASS；包内 `result.json` 绑定 Trino `484`、QueryId `20261211_040312_00005_79g29`，`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。Run92 `trino-484-xduckdb-native-compose` 与 `trino-484-xduckdb-iceberg` 仍未出现。失败直接原因是 docs contract audit 在 GitHub 独立 checkout 中把 Codex 工作区外证据链接判为断链，`UNIT_EXIT=1`、`DOCS_CONTRACT_EXIT=1`；R422 已完成可移植性修复候选，精确提交与新 Run 待推送读回。R408 中的未提交 source / workflow / tests / docs 候选已由 `9a4fa20`、`caa0e03`、`48b21a7` 收口并推送；R408 作为历史边界保留，但不再代表当前 source/workflow/tests dirty 状态。最近完整闭合的权威远端 CI 是 Run91 [`48705379475`](https://github.com/enjay-s/XDuckDB/actions/runs/48705379475)，标题 `Refresh DuckWorker evidence boundaries`，触发时间 `2026-12-11T03:23:06Z`，公开页面已为 `Success`，`supply-chain`、`java-reference`、`native-compose` 与 `test` 四个 Job 均成功。R410 已闭合 Run91 reference Artifact `trino-484-iceberg-reference`：ID `16483781161`，ZIP `81210` bytes，SHA256 `d0c86758ce10bded6f0d6cb73c11b6346d332619c6a5d3261cddc5c589e3a270` 与页面 digest 一致，`unzip -t` PASS；包内 `result.json` 绑定 Trino `484`、QueryId `20261211_032418_00005_ikc8d`，`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R414 已闭合 Run91 native-compose Artifact `trino-484-xduckdb-native-compose`：ID `16485100413`，ZIP `257346` bytes，SHA256 `9ad0c719e9d6ddb505699aca1b125ff4a992b2deb0370ffd72b42a9a823803c5` 与页面 digest 一致，`unzip -t` PASS；包内 TPC-H SF1 q01–q22 `22/22 PASS`、native demo `6/6` Task `FINISHED`、8 张表 snapshot readback 全匹配。R415 已闭合 Run91 main/test Artifact `trino-484-xduckdb-iceberg`：ID `16483579558`，ZIP `571955` bytes，SHA256 `c5ef99effceeb96cfb1d57cfbfe9b8a365fffa02d4c97bb45298248f65710f34` 与页面 digest 一致，`unzip -t` PASS；包内 `worker_source_commit=48b21a7...`、`worker_source_dirty=false`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory、post-load、JDBC / S3 Iceberg 差分均有证据。因此 Run91 / `48b21a7` 的公开 CI / 三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`；当前远端 HEAD `1375273` 的 reference 与 native-compose Artifact 已分别通过，但整 Run 已因 supply-chain 失败改判 `FAIL/PARTIAL`，main/test Artifact 仍未闭合。

R409 本地聚焦 Gate 已通过：37 个 unittest 为 `OK`，`contract_comment_audit`、`header_contract_audit`、`comment_token_audit.py src src`、`workflow_command_audit`、`docs_contract_audit` 和 `doc_freshness_audit` 均为 `PASS`。这些只证明当前提交的本地静态/治理层，不替代 final image、SBOM/Grype 或生产 canary。Run91 三件 Artifact 内容层证据见 `test/detail/duckworker/2026-12-11-r410-run91-reference-artifact-content/summary.md`、`test/detail/duckworker/2026-12-11-r414-run91-native-artifact-content/summary.md` 与 `test/detail/duckworker/2026-12-11-r415-run91-main-artifact-content/summary.md`；R409/R411/R413 保留为等待过程证据。

R423 继续只读轮询 Run92，确认 `supply-chain` 仍 failed，`java-reference` 与 `native-compose` 仍成功，`test` job `149731222929` 仍 `currently running`，`trino-484-xduckdb-iceberg` 主链路 Artifact 仍未出现。该项只关闭一次等待证据，不改变 Run92 已失败和主链路 Artifact 未闭合事实；当前 `1375273` 仍为 `FAIL_PARTIAL_SUPPLY_CHAIN_FAILED_RUNTIME_TEST_STILL_RUNNING`。

上一闭合文档基线是 `796dbda2a4a8c6ef059af8e6386e9ce4c637d42b`，R387 曾读回本地 `HEAD` 与 `origin/main` 一致。R398 读回该基线对应 Run90 [`48695946374`](https://github.com/enjay-s/XDuckDB/actions/runs/48695946374)，标题 `Document R384 docs gate closeout`；公开 Run 页面已为 `Success`，`supply-chain`、`java-reference`、`native-compose` 与 `test` 均终态成功。reference Artifact `trino-484-iceberg-reference` ID `16479635758` 已由 R392 完成 ZIP SHA256、`unzip` 和 QueryId/行集复算，ZIP SHA256 为 `e0e2942bd4e9204994ef7502beb5104a689899bbc2b8648b512b5ebc6523ad05`。native-compose Artifact ID `16479639003` 已由 R395 闭合，ZIP SHA256 `8e1de84a14b5f0afd78be03f92fea51703316a774f65a9f88ed178e0cc581235`，包内 TPC-H SF1 q01–q22 `22/22 PASS`，native task `240/240 FINISHED`，8 表 snapshot readback 全匹配，写拒绝为 `PERMISSION_DENIED`。main/test Artifact `trino-484-xduckdb-iceberg` ID `16481241824` 已由 R398 闭合，ZIP SHA256 `8061e3f3e9affd6693799db57c3fd650bcfeb725017f4177ff321ea21e31c956`，`unzip -t` PASS；包内 `worker_source_commit=796dbda...`、`worker_source_dirty=false`、Trino `e2d50bb7...`；tiny TPC-H `22/22 PASS` 且 Java/Native 各 `221` 个 Task 全 `FINISHED`，REST/S3 SF1 TPC-H `22/22 PASS` 且 Java/Native 各 `240` 个 Task 全 `FINISHED`，SF1 并发 `32/32 PASS` 且 `350` 个 Task 全 `FINISHED`，`query-memory` 与 `post-load` 均 `PASS`。因此 Run90 / `796dbda` 的精确公开 CI / Artifact 内容层为 `PASS_LIMITED_SCOPE`。

R398 已刷新上述 Run90 main/test Artifact 边界：`trino-484-xduckdb-iceberg` 已能通过 artifact-id 入口下载 ZIP，SHA256 `8061e3f3e9affd6693799db57c3fd650bcfeb725017f4177ff321ea21e31c956`，`unzip` PASS，包内 identity、tiny/SF1 TPC-H、SF1 并发、query-memory、post-load、JDBC/S3 差分和 Worker-loss 恢复证据已复算。因此 Run90 / `796dbda` 的精确公开 CI / Artifact 内容层改判为 `PASS_LIMITED_SCOPE`；这仍不等同于企业生产 `VERIFIED`。

Run88 的公开 CI/Artifact 层在 GitHub Actions 单宿主机、公开 fixture、双 Worker/Compose 拓扑中为 `PASS_LIMITED_SCOPE`。它覆盖 tiny/SF1 TPC-H、并发、JDBC/S3 Iceberg 差分、TLS 负向、写拒绝和 Worker-loss 恢复；其中 S3 Worker-loss 原 QueryId 按预期 `FAILED`，恢复 QueryId 的 `6` 个 Task 全部 `FINISHED` 且行集一致。Run87 的三件 Artifact 也已由 R363 完整闭合，可作为相邻历史基线。企业生产替换仍为 `PARTIAL`，因为跨物理主机、生产 Catalog/HDFS/真实数据、长稳泄漏、等资源性能、最终镜像 SBOM/Grype、灰度回滚和独立 Review 尚未闭合。更早的 Run86 / `b69d2d2`、Run85 / `0ac5929` 和 Run83 / `93faf62` 保留为历史闭合基线。

R383 已把安全 / 漏洞治理拆成 owner action matrix：final image / supply-chain、源码 dirty、Trino runtime security、Java plugin inventory、SeaweedFS fixture、security/compliance、release governance 和生产部署安全分别有明确待补证据。该矩阵只说明下一步 owner 和证据，不生成正式 VEX、不替安全 owner 接受风险，也不关闭 final image SBOM/Grype。

R385 已把 canary / rollback / observability 拆成 owner matrix：候选身份、跨主机验证、本机进程排空/回退、Compose 换版/回退、生产 canary、自动回滚、观测接口、停止条件和 incident collect 分别有明确状态。仓内 runbook 与接口合同存在，历史本机/Compose 演练可作为局部演练证据；生产 canary、自动回滚、生产 dashboard / alert、跨物理主机验证仍为 `NOT_RUN`，不关闭企业级准出。

R386 已把 production canary 的硬前置拆成 Go / No-Go preflight。当前判定为 `NO_GO/PARTIAL`：Run88 公开 CI / Artifact 内容层为 `GO_LIMITED_SCOPE`，但 final image identity、final image SBOM/Grype、源码输入干净度、安全 VEX / risk acceptance、GitHub 平台发布保护、跨主机验证、canary target/data window、生产 dashboard / alert、停止阈值、正式回滚演练和 production canary execution 均未满足进入生产 canary 的前置条件。

R387 重新核对 final image preflight 后，源码输入干净度不再是当前观测点的 blocker：`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb` 的 status/diff 均为空，状态改为 `CLEAN_OBSERVED_FOR_DOCKERFILE_INPUTS`。R398 已把当前 `796dbda...` 精确 CI / Artifact 推进到 Run90 `Success` 和三件 Artifact 内容闭合。final image identity、final image SBOM/Grype、安全 VEX / risk acceptance、GitHub 平台发布保护、跨主机验证、canary target/data window、生产 dashboard / alert、停止阈值、正式回滚演练和 production canary execution 仍未闭合，所以 production canary 仍为 `NO_GO/PARTIAL`。

R398 仅把当时 HEAD / Run90 的公开 CI / Artifact 内容层推进为 `PASS_LIMITED_SCOPE`；production canary 的判定不变，仍为 `NO_GO/PARTIAL`。

R399 继续复核 final Docker image owner：当前 `796dbda...` 的 Dockerfile 构建输入
`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`
仍无 status/diff 输出，维持 `CLEAN_OBSERVED_FOR_DOCKERFILE_INPUTS`；但 Docker daemon 仍不可连接，
buildx 默认 builder 为 `error`，`podman/buildah/nerdctl/skopeo/syft/grype/buildctl/rootlesskit/buildkitd`
当前 PATH 均未找到。因此 final image build、image digest、SPDX/CycloneDX SBOM、Grype JSON 和
同一 final image 运行回读仍为 `BLOCKED_ENV/NOT_RUN`，production canary 仍为 `NO_GO/PARTIAL`。
证据见 `test/detail/duckworker/2026-12-11-r399-final-image-env-recheck-current-head/summary.md`。

R400 继续复核 GitHub 平台保护：匿名 API core remaining 为 `0`，repo、branch、branch protection、
rulesets 和 workflows 端点响应体均为 rate-limit message，不是有效平台配置。仓内治理材料继续只算
`PRESENT_CONTRACT_ONLY`，required review、CODEOWNERS review、required checks、signed commits 和
rulesets 仍为 `NOT_VERIFIED`；发布治理仍为 `PARTIAL_WITH_PLATFORM_UNVERIFIED`。证据见
`test/detail/duckworker/2026-12-11-r400-platform-protection-recheck/summary.md`。

R401 刷新 production canary Go / No-Go：将 R386 的 Run88 / `5c18e200...` 口径重绑到当前
Run90 / `796dbda...`。当前 `exact_commit_public_ci_artifact=GO_LIMITED_SCOPE`，因为 R398 已闭合
当前 HEAD 三件 Artifact 内容；`source_input_cleanliness=GO_LIMITED_SCOPE`，因为 R399 已在当前观测点
确认 Dockerfile build inputs clean。但 final image identity、final image SBOM/Grype、formal VEX /
security owner acceptance、GitHub 平台强制保护、跨主机验证、production canary 目标与数据窗口、
生产 dashboard / alert、停止阈值、正式回滚演练和 production canary execution 仍为 `NO_GO`。因此
production canary 仍为 `NO_GO/PARTIAL`，企业级整体仍为 `PARTIAL`；本轮没有生产 canary、没有 Docker
build、没有镜像或 SBOM/Grype、没有产品代码变更、没有提交或推送。证据见
`test/detail/duckworker/2026-12-11-r401-production-canary-go-no-go-refresh/summary.md`。

R405 进一步把安全 owner 接受输入包固化到
`test/detail/duckworker/2026-12-11-r405-security-owner-acceptance-package/`：当前可交给 owner 审阅的正向
材料包括 Run90 Artifact 内容层、R402 Artifact payload Syft/Grype、R404 Dockerfile copied input scan 和
R399 build input clean observation，均只能算 `PASS_LIMITED_SCOPE` 或 `GO_LIMITED_SCOPE`。该包不生成正式
VEX、不替安全 owner 接受风险；final image identity/SBOM/Grype、Trino runtime findings 分诊、平台保护、
cross-host validation、正式回滚演练和 production canary 仍为 `NO_GO` 或 `NOT_RUN`，security owner
acceptance 仍 `NOT_ACCEPTED`，企业级整体仍 `PARTIAL`。

R406 后置状态核对发现当前工作树 Dockerfile `src/` 输入范围已有 4 个 comment-only dirty header：
`src/server/trino_node.hpp`、`src/task/bigint_join.hpp`、`src/task/scan_aggregation_pipeline.hpp`、
`src/task/scan_task.hpp`。这些只读 diff 目前只显示中文合同注释新增，但仍属于 build input，所以不能把
R399/R404 的历史 clean input 结论外推为当前工作树可直接构建 final image。后续 final image 只能在这 4 个
dirty 收口并触发新精确 SHA CI / Artifact 后构建，或从干净 `796dbda...` source 在受控 builder 上构建并重查输入。

R407 使用仓内 `tests/comment_token_audit.py` 验证上述 4 个 dirty header 相对 `HEAD` 的非注释 token 流等价，
4 个文件全部 `PASS`。这只把 source dirty 类型确认成 `DIRTY_COMMENT_ONLY_VERIFIED`，不恢复 source input clean；
直接从当前工作树构建 final image 仍为 `NO_GO/SOURCE_INPUT_DIRTY`。同轮 GitHub API core `remaining=0`，
平台保护仍无法匿名读回。

R408 进一步修正候选边界：当前本地 worktree 有 `22` 条 porcelain 状态，不只是 4 个 header。除 Dockerfile
`src/` 输入中的 4 个 comment-only dirty header 外，还存在 `.github/workflows/build.yml`、测试审计脚本、
根 Markdown、仓内 docs 和 4 个未跟踪测试脚本。`796dbda...` / Run90 仍是干净远端候选，公开 CI / 三件
Artifact 内容层为 `PASS_LIMITED_SCOPE`；但当前 worktree 作为候选与 Run90 身份不一致，不能继承 Run90
准出。若继续用 `796dbda...`，后续应从 clean checkout / source archive 在受控 builder 构建 final image
并重查输入；若采用当前 worktree 改动，必须先 owner 收口、提交、触发新精确 SHA CI / Artifact，再进入
final image / SBOM / Grype。证据见
`test/detail/duckworker/2026-12-11-r408-current-worktree-enterprise-candidate-audit/summary.md`。

R409/R410/R411/R413/R414/R415 已把 R408 的未提交候选推进为当前 `main@48b21a7cd6aadb7e4bad211a467ed9092b722736`，并闭合 Run91 reference、native-compose 与 main/test 三件 Artifact 内容。完整候选现在从 `NO_GO_SOURCE_INPUT_DIRTY_AND_UNCOMMITTED_GOVERNANCE_INPUTS` 改为 `PASS_LIMITED_SCOPE_PUBLIC_CI_ARTIFACT_CONTENT`。后续可以继续进入 final image / SBOM / Grype；final image、安全 owner、平台保护和 production canary 缺口不变。

R416 在 Run91 内容层闭合后复查 final image 与平台保护 owner：当时 `HEAD` 与 `origin/main` 为 `48b21a7cd6aadb7e4bad211a467ed9092b722736`；`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`.github/workflows`、`tests`、`README.md`、`CONTRIBUTING.md`、`THIRD_PARTY_NOTICES.md`、`docs/capability-matrix.md`、`docs/comment-contracts.md` 的 `git status --short` 与 `git diff --stat` 均无输出，构建/治理输入为 `CLEAN_OBSERVED_FOR_BUILD_INPUTS`。R418 进一步证明当前远端 `1375273` 相对 `48b21a7` 不改变上述构建/治理输入。但 Docker daemon 仍不可连接，buildx default builder 为 `error`，`podman/buildah/nerdctl/skopeo/syft/grype/buildctl/rootlesskit/buildkitd` 不在 PATH，因此 final image build、image / registry digest、SPDX/CycloneDX SBOM、Grype JSON / DB 状态和同一 final image 运行回读仍为 `BLOCKED_ENV/NOT_RUN`。GitHub API core `remaining=0`，`branches/main/protection` 与 `rulesets` 均 HTTP `403` / rate limit exceeded；branch protection、rulesets、required checks、required review、CODEOWNERS review 与 signed commits 仍为 `NOT_VERIFIED`，发布治理继续 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。证据见 `test/detail/duckworker/2026-12-11-r416-final-image-platform-recheck-after-run91/summary.md`、`test/detail/duckworker/2026-12-11-r417-local-doc-head-identity-drift/summary.md` 和 `test/detail/duckworker/2026-12-11-r418-remote-1375273-run92-readback/summary.md`。

本轮本地注释合同、workflow 命令、文档链接/HTTP 路由/SVG 合同、21 个 Python 测试、供应链 manifest 和 `git diff --check` 均通过。新增文档合同 Gate 会校验 Markdown 相对链接、反引号内源码路径、`docs/api.md` 与源码路由、出站 client 锚点以及 SVG 自包含/可访问元数据；合同注释已扩展到 46 个高风险入口，并补入 JSON `string_view` 与 `yyjson_val*` 生命周期合同。三个 C++ 头文件相对 `HEAD` 的非注释 token 流逐 token 相同，说明本轮 C++ 变更仅增加合同注释。受控 GCC11 Runtime 的既有 Release CTest 在低争用窗口复跑为 `5/5 PASS`，总耗时 119.36 秒；高负载窗口曾出现第 5 项外层超时但四个内部场景均 PASS，低争用复跑已排除稳定失败。这些本地 Gate 不替代当前新提交的精确 SHA CI。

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
| 精确提交 CI | 当前已闭合 SHA 的公开 Job 全部终态成功，而不是仅最近一次历史 Run 成功。 | `77605aa` 的 Run137 `48966752706` 已冻结公开 HTML，顶层 `Status Success`，五个 Job 均为 `data-concluded=true`，页面终态和 Artifact identity 均绑定同一 SHA。因此 `77605aa` 精确公开 CI 为 `PASS_LIMITED_SCOPE_RUN137_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。本轮 closeout 文档提交会产生新 SHA 和 Run138，Run137 结论不能迁移。 |
| Artifact 完整性 | 下载 Artifact，校验 ZIP/SHA256 与 GitHub digest，检查 `identity.json` 中源码 SHA、dirty 状态、DuckDB/镜像身份。 | Run137 四件 Artifact 均已校验：final-image `16614491203`、reference `16613522569`、main/test `16614823520`、native-compose `16614896267`；ZIP SHA256 分别为 `d738e03b1619b151e1b7cce002b0e3df455b1e5a822b1b3c124a09b2b983eacf`、`c1db86d397c937357721fdb6580e52a34f2a5995f7545bc19a1a17dab842d86e`、`1e55e47cde5c8dd7ee9af6ec3493ecb0ff260c7052860eff1c6fcf1088befe48`、`0cdbdff2210aa55d46b18261b4e6096e6bdb2f4edf7326828539128b2de5d97a`，均通过 ZIP 完整性检查且严格语义复算 `ERROR_COUNT=0`。TPC-H identity 为 `worker_source_commit=77605aa…`、`worker_source_dirty=false`、Trino `e2d50bb…1d01`；final-image identity 同绑定 `77605aa`，image ID 为 `sha256:cf405a74…0db8e`。 |
| 正确性差分 | 与原版 Trino Java Worker 使用同一 Iceberg 快照比较结果、类型、NULL、重复行和错误类别。 | 已覆盖 TPC-H tiny/SF1/SF10、布尔、删除、schema/partition evolution、集合运算和窗口等；生产数据形态仍需抽样。 |
| 路由证据 | 每个数据 Stage 和 Task 记录实际 Worker、实例、终态、split 数和交换量。 | 单机双 Worker 和 Compose 已验证；跨物理主机待验收。 |
| 协议兼容 | TaskUpdate、output buffers、TaskStatus、Page token、ACK、DELETE、失败头和 JWT/TLS 与 Trino 484 一致。 | 有 Java Page oracle、HTTP 组件测试、token gap 测试和真实 Coordinator 差分。 |
| 资源与背压 | Query/Node Exchange 额度、DuckDB memory limit、spill、RSS、HTTP 副本和 cgroup 口径分别测量。 | 有资源限额和余额回收测试；等资源、等规格和长期内存曲线待补。 |
| 稳定性 | 并发、慢消费者、网络中断、Worker 掉线、Task 取消、SIGTERM/SIGINT、重复 POST 和迟到 DELETE 均有确定终态。 | 多项故障注入和排空测试已通过；完整故障矩阵和长稳泄漏未闭合。 |
| 性能 | 固定快照、硬件、CPU 绑定、缓存、并发和资源配置下与 Java Worker 配对，报告墙钟、CPU、RSS、交换量和 P50/P95/P99。 | 有小型配对和 SF1/SF10 结果；不等同于企业等资源性能准出。 |
| 安全 | JWT、TLS、Exchange peer 白名单、只读访问控制、凭据注入、日志脱敏和私钥扫描通过。 | 有 HTTPS/白名单/写入拒绝测试；生产安全评审、密钥管理和认证审计未闭合。 |
| 供应链 | 源码 SBOM、镜像层 SBOM、漏洞分诊、许可证归集、依赖签名/provenance、镜像 digest 和构建可复现性闭合。 | Run137 已闭合四件公开 Artifact 的内容语义和 SHA256，并读回 final image identity、runtime fingerprints、Syft SPDX SBOM、Grype JSON 和 checksum；Run137 Critical/High gate 结果为 Critical `0`、High `0`。Medium `60`、Low `7`、Negligible `2`、37 个唯一 CVE 仍需 security owner/VEX/risk acceptance，SPDX `NOASSERTION` 和 Trino 484 runtime findings 仍需 compliance/security owner 分诊。 |
| 发布治理 | 分支保护、required review、CODEOWNERS、CI 必需检查、签名提交、发布说明和回滚演练启用。 | 历史只读复核读到匿名视图 `branches/main.protected=false`，认证 API 或管理员视图仍未取得，required review、code-owner review、required checks、rulesets 和签名提交不能判定为已强制。Run137 五个 Job 成功只证明 `77605aa` 的公开 CI 合同可执行，不能替代平台治理读回，发布治理为 `PARTIAL_WITH_PLATFORM_UNVERIFIED`。 |
| 灰度与回滚 | 支持按节点摘除、在途 Task 排空、新旧镜像并存、回退到已知 SHA，并验证新查询恢复。 | R385 确认已有本机进程排空/回退和 Compose 换版/回退演练，可作为 `LOCAL_REHEARSAL_PASS/PARTIAL`；生产 canary、流量比例、监控阈值和自动回滚仍 `NOT_RUN`，需人工批准和目标环境证据。 |
| 可观测性 | QueryId、Stage/Task、错误码、exchange timing、资源计数、日志和指标可关联且不含凭据。 | 有 `/v1/xduckdb/metrics`、`/v1/memory`、exchange-timing、503 reason 和 Runner 证据；生产 dashboard、alert、日志关联和 incident collect 演练未在本仓闭合。 |
| 生产 canary 准入 | final image、安全裁决、发布治理、跨主机目标环境、观测阈值和回滚演练全部为 `GO` 后才允许执行。 | Run137 / `77605aa` 的公开 CI、四件 Artifact、严格语义复算、全 Artifact 日志脱敏、final image identity/SBOM/Grype 和 Critical/High gate 已闭合为 `PASS_LIMITED_SCOPE`，但 security/compliance owner 对 37 个唯一 CVE、Medium/Low findings、SPDX 许可证/provenance 与 Trino runtime findings 的裁决、平台发布保护、跨主机目标环境、观测阈值、回滚演练和 production canary execution 仍需单独闭合，production canary 仍为 `NO_GO/PARTIAL_NO_GO`。不能用公开 CI、历史本机演练、clean input observation 或接口合同替代生产 canary 授权。 |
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
