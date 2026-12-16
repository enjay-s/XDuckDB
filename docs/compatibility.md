# XDuckDB 兼容性

XDuckDB 在原版 Trino 484 的专用只读集群中替换计算 Worker。客户端仍连接 Trino Coordinator，SQL 解析、访问控制、计划优化、Iceberg 快照选择和 Task 派发由 Coordinator 负责。

## 当前权威状态（R669 校订，2026-12-13）

本文保存兼容性与 CI/Artifact 时间线。最新已推送身份、提交后的新 Run 和实时状态以 [发布准出清单](release-readiness.md) 与 [供应链审计入口](supply-chain.md) 为准。

## 当前内容闭合基线（Run226，2026-12-16 回写）

当前最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`c11bd6d5b3b3ebee5276974b6955671ec5a8fa3f`](https://github.com/enjay-s/XDuckDB/commit/c11bd6d5b3b3ebee5276974b6955671ec5a8fa3f)，标题为 `docs: Record Run225 artifact acceptance`。Run226 [`49683623384`](https://github.com/enjay-s/XDuckDB/actions/runs/49683623384) 五个 Job 均成功，总时长 `28m 24s`，Job 耗时为 `supply-chain 26s`、`test 28m 20s`、`native-compose 19m 32s`、`final-image-supply-chain 23m 55s`、`java-reference 1m 20s`。本轮完成四件 Artifact ID、ZIP SHA256、ZIP 完整性、identity 和语义复算，结果为 `PASS_RUN226_ARTIFACT_SEMANTIC_SCOPE`。

Run226 的 Reference QueryId `20261216_002919_00005_dceus` 两行相等；Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组和 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。Worker-loss 原查询 `20261216_005025_00041_w2ti3` 按合同失败 `TOO_MANY_REQUESTS_FAILED`，恢复查询 `20261216_005050_00071_w2ti3` 为 `6/6 FINISHED` 且 6 行匹配。Native Compose `22/22 PASS`、15 组比较通过、三个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`、双 Worker 退出码 0。Final image 绑定 `c11bd6d`、`source_drift=false`，Grype 顶层 65 matches（Critical/High 0、Medium 56、Low 7、Negligible 2）。Run226 结论只绑定 `c11bd6d`，不能迁移给本轮文档提交或后续身份。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围，企业生产替换保持 `PARTIAL_NO_GO`。

| Run226 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16946048286` | `143b16ac3ed087c885a92ce1dcad1a0bf67dc74b247f8e76be1f8b0ceefd0834` | QueryId `20261216_002919_00005_dceus`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16948272679` | `d8965182c16c6971aa2d2110ca2010dd384da823f7aa8f5065c578c3057bcdcc` | `worker_source_commit=c11bd6d`、`source_drift=false`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16949087055` | `a799f3abc59ee9575bacac05cceb922807e4aafdd7e50ff41b2b5c772f239f2b` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16949531172` | `91d1dec1ac5608a49198eaa5c74750eebfee6eedc107d544e773f5c1b292f337` | Image ID `sha256:5ec46cfa39884799874a31d7c38b893451382980a2ee075cc9d6606ba1e28b4b`；Artifact 内 image tar SHA256 `4d6344a8d3aaee0572db5d450234c2daa2eae5885f2a8686486ddc4af6d59739`；Grype 65 matches，Critical/High 0，Medium `56`、Low `7`、Negligible `2`，48 not-fixed、17 wont-fix；raw license gate `FAIL`，enriched gate `PASS_LIMITED_SCOPE`。 |

## 相邻内容闭合基线（Run225，2026-12-16 回写）

Run225 / [`4e5f9535f29bd89a8f32ad8e97161a65f26009fe`](https://github.com/enjay-s/XDuckDB/commit/4e5f9535f29bd89a8f32ad8e97161a65f26009fe) 保留为相邻完整 Artifact 闭合基线，标题为 `docs: Record Run224 artifact acceptance`。Run225 [`49677080898`](https://github.com/enjay-s/XDuckDB/actions/runs/49677080898) 五个 Job 均成功，结果为 `PASS_RUN225_ARTIFACT_SEMANTIC_SCOPE`；Run225 结论只绑定 `4e5f953`，不能迁移给 Run226。

| Run225 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16944176614` | `0dfac411634a0bc0f200ad33bfb5b19981ae5f118491d2bcc302cb4b9af89f5c` | QueryId `20261215_234759_00005_ust35`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16943889867` | `1f62df683d7841849a81dfdddb7be94d26453af37044962de594fd6c788e9ab2` | `worker_source_commit=4e5f953`、`source_drift=false`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16945901590` | `eada96728f03252c7bde8074870b3b7d9075f35eb0eb17acc89984b3cbadbfdc` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16946061111` | `d250b8165ae438e1d965768ffd1809adb6650a2cc532131b48230abd77e5a287` | Image ID `sha256:1a281fcaa848e0a0a1163f05b72c11cb1bcc4609a7b4b059560df5612f5c0d13`；Artifact 内 image tar SHA256 `51c4b9c6492f0091eb78844b99fc4b909d5e0b3c0cd28927757247888cf93f99`；Grype 65 matches，Critical/High 0，Medium `56`、Low `7`、Negligible `2`，48 not-fixed、17 wont-fix；raw license gate `FAIL`，enriched gate `PASS_LIMITED_SCOPE`。 |

## 相邻内容闭合基线（Run224，2026-12-16 回写）

Run224 / [`39694cdca00f6fdfa71809791211d6e7332a0b94`](https://github.com/enjay-s/XDuckDB/commit/39694cdca00f6fdfa71809791211d6e7332a0b94) 保留为相邻完整 Artifact 闭合基线，标题为 `docs: Record Run223 artifact verification`。Run224 [`49670176432`](https://github.com/enjay-s/XDuckDB/actions/runs/49670176432) 五个 Job 均成功，结果为 `PASS_RUN224_ARTIFACT_SEMANTIC_SCOPE`；Run224 结论只绑定 `39694cd`，不能迁移给 Run225。

| Run224 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16941151218` | `baeda00b6b10c756311ad08820138a42965f6573adb332a6d290ec79b10fa756` | QueryId `20261215_230658_00005_qafx3`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16943281539` | `a65546f4e3972e0b7d8de2a625d46af78df57066fae14dc8907f2d8b9c3c9ee2` | `worker_source_commit=39694cd`、`dirty=false`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16943010833` | `e1a601d327e00737423f64ed25384a47afae72e984748ddde9a84ad84dd714be` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16942943436` | `4bbba84c21079eb6256f9c96e0b9ed96777dd1c0011096b06a9c6cdb75f4cf7c` | Image ID `sha256:4aba4f473e76ed86944032ce1b72a7ea4d6e65c47219c42e675b335790d14b8b`；Artifact 内 image tar SHA256 `417aeee14518d4593e8eb5c3727ee16fc8c20aec6a7eedc4d389c285b1fe7b6c`；Grype 65 matches，Critical/High 0，Medium `56`、Low `7`、Negligible `2`，48 not-fixed、17 wont-fix；raw license gate `FAIL`，enriched gate `PASS_LIMITED_SCOPE`。 |

## 相邻内容闭合基线（Run223，2026-12-16 回写）

Run223 / [`6c205861526f545832879b78b967b6910bbc0305`](https://github.com/enjay-s/XDuckDB/commit/6c205861526f545832879b78b967b6910bbc0305) 保留为相邻完整 Artifact 闭合基线，标题为 `docs: Record Run222 artifact acceptance`。Run223 [`49662521597`](https://github.com/enjay-s/XDuckDB/actions/runs/49662521597) 五个 Job 均成功，结果为 `PASS_RUN223_ARTIFACT_SEMANTIC_SCOPE`；Run223 结论只绑定 `6c20586`，不能迁移给 Run224。

| Run223 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16937029962` | `a189b355ea0556738b5d3d02191d2dbc78ff18a16625ad0601cba6611d86e0ff` | QueryId `20261215_222440_00005_huzpn`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16940830672` | `c81bd9a79ec7d141270e9cb3417a67c903a9fb0d1a4832fa541bae3aa14a1a2b` | `worker_source_commit=6c20586`、`dirty=false`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16939416272` | `76db0d29df5c8349c085e72355391fb7cca06cda495a4159be38da6d9c14e13f` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16936819946` | `5ce8f97c503685f73ad1fe69e410a13c4d0fdef8fd18e359f6e8030a00edd624` | Image ID `sha256:4d4039727286e0ccb5af3791fc4b2d8920771c6e3a08ef6e009308d2a58271c3`；Artifact 内 image tar SHA256 `43648a7620e512463a809dc1f0a8a6044910a15d48fd3986f90bbd65e6351524`；Grype 65 matches，Critical/High 0，Medium `56`、Low `7`、Negligible `2`，48 not-fixed、17 wont-fix；raw license gate `FAIL`，enriched gate `PASS_LIMITED_SCOPE`。 |

## 相邻内容闭合基线（Run222，2026-12-16 回写）

Run222 / [`964192eed4c5fc0dc6163caed8eb4b68e58028ad`](https://github.com/enjay-s/XDuckDB/commit/964192eed4c5fc0dc6163caed8eb4b68e58028ad) 保留为更早完整 Artifact 闭合基线，标题为 `Guard window function signatures`。Run222 [`49651374643`](https://github.com/enjay-s/XDuckDB/actions/runs/49651374643) 五个 Job 均成功，结果为 `PASS_RUN222_ARTIFACT_SEMANTIC_SCOPE`；Run222 结论只绑定 `964192e`，不能迁移给 Run224。

| Run222 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16931848042` | `504f71c537e127188d08f47f8be8d8737e7e16ce1261b37e2509e25d8906503b` | QueryId `20261215_212725_00005_5tb9p`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16934881625` | `0a54cbdd0ff7453d1a0e9c47dd3d3be91512501d14d933dc95ef2f4a0cdc7f25` | `worker_source_commit=964192e`、`dirty=false`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16933573572` | `2e3ffe3910c8da2ea0ad80269b4d68e6a3fcb24bc831f25d8df1682593e717f0` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16932759253` | `4391565d55334253b7b222972b345f95a7440cbef376fe8720cd0018fb6e1491` | Image ID `sha256:dd0297c73cdacbb039e4e8f2f73216bc76402233c13ffd6a2101fa582d7c5392`；Artifact 内 image tar SHA256 `dc6e8e1eed2712c73e7d33cd83fe3e24b836ac1eb731ebb9ae4e2246a3119840`；Grype 65 matches，Critical/High 0，Medium `56`、Low `7`、Negligible `2`，48 not-fixed、17 wont-fix；raw license gate `FAIL`，enriched gate `PASS_LIMITED_SCOPE`。 |

## 相邻内容闭合基线（Run209，2026-12-15 回写）

Run209 / [`5eabbea256357c078196c92ae66fec3a1504f5d5`](https://github.com/enjay-s/XDuckDB/commit/5eabbea256357c078196c92ae66fec3a1504f5d5) 保留为更早完整 Artifact 闭合基线，标题为 `docs: Refresh Run208 readiness identity`。Run209 [`49488078820`](https://github.com/enjay-s/XDuckDB/actions/runs/49488078820) 五个 Job 均成功，结果为 `PASS_RUN209_ARTIFACT_SEMANTIC_SCOPE`；Run209 结论只绑定 `5eabbea`，不能迁移给 Run224。

## 更早内容闭合基线（R832，Run208，2026-12-15 回写）

Run208 / [`e8d506c6429d873e639a74826789d75ac0ecaea9`](https://github.com/enjay-s/XDuckDB/commit/e8d506c6429d873e639a74826789d75ac0ecaea9) 保留为历史完整 Artifact 闭合基线，标题为 `Add configuration documentation contract gate`。Run208 [`49474750718`](https://github.com/enjay-s/XDuckDB/actions/runs/49474750718) 五个 Job 均成功，总时长 `36m 25s`，Job 耗时为 `supply-chain 21s`、`test 36m 22s`、`native-compose 17m 31s`、`final-image-supply-chain 18m 43s`、`java-reference 1m 17s`。完成四件 Artifact ID、ZIP SHA256、ZIP 完整性、identity 和语义复算，结果为 `PASS_RUN208_ARTIFACT_SEMANTIC_SCOPE`。

| Run209 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16853529183` | `9422ecfee99e607c6989c005c20cd558f308bb0108a06914f53a9f7ef60b4725` | QueryId `20261215_072816_00005_9zamn`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16855972128` | `81894008b98bfdfc9f6c2368712596869dc411af976c5190754d46ff057f7ade` | `worker_source_commit=5eabbea`、`dirty=false`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16856905223` | `3dfd778fef0764f985b216384f30d07bc226648c4f2b6429572e4938211a5c33` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16855467380` | `d7e1b67981b39bb5654557ea88fe7e9d595c9cb091d3fc6d146fa52259433c3e` | Image ID `sha256:06fa4ecf97043ec225966ba1a2848998b5d2b11009a827cf2fc9a77cc4e9bde6`；Artifact 内 image tar SHA256 `9c4567a8603e86a5013a5b8250ff742a253eb4eb2f4be12c6fa34cad81097092`；Grype 65 matches，Medium `56`、Low `7`、Negligible `2`，48 not-fixed、17 wont-fix；Raw SPDX 95 packages、3847 files、2915 relationships，enriched owner SPDX 98 packages、3847 files、2921 relationships。 |

| Run208 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16848343754` | `d7f0e3531527e8149eb9262a14bc38e1a3da280cc2a873d88c0090f267eed1d0` | QueryId `20261215_055520_00005_t2g4y`，2 行多重集相等。 |
| `trino-484-xduckdb-iceberg` | `16851010903` | `f77ce807ea3b16a2b09f78df8d8c013becc437c459a7c0c3840d22d8a3b69866` | `worker_source_commit=e8d506c`、`dirty=false`，Trino `e2d50bb7…1d01`，Tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，各 138 Task `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16849143291` | `83da353603d40ea40077623723c9afc0d4bd93b95380baf8b9e205efc07b51bd` | TPC-H `22/22 PASS`、15 组行多重集通过、3 个 LIMIT 合同通过、写操作 `PERMISSION_DENIED`，双 Worker 退出码 0。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16850017692` | `5c415a5264c3ae7b53e497e99ba51417997e1bbade27feeedece4c8c1a4285e4` | Image ID `sha256:c5b174e7b717f72cd015808ffc5b04170f363f62884e22157a92a32f2c54c882`；Artifact 内 image tar SHA256 `2b83c278927707dc299b721562340ecdb1e0d23f4fd205b9409d7d6ab26c16b5`；Grype 69 matches，Medium `60`、Low `7`、Negligible `2`，52 not-fixed、17 wont-fix；原始 SPDX 95 packages、3847 files、2915 relationships、84 个 `NOASSERTION` package。 |

S3 Worker-loss 原查询 `20261215_062245_00040_ncjrq` 按合同失败 `TOO_MANY_REQUESTS_FAILED`，恢复查询 `20261215_062307_00064_ncjrq` 为 `6/6 FINISHED` 且 6 行匹配。Run208 结论只绑定 `e8d506c`，不能迁移给本轮文档提交、Run209 或后续身份。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围，企业生产替换保持 `PARTIAL_NO_GO`。

Run191 / `aeb20acb1df534446b4b6c3667d0c3ab8de40494` 是相邻完整 Artifact 闭合基线，R817 已完成同一范围严格复算。Run191 结论只绑定 `aeb20ac`，不能迁移给 Run208。

## 相邻内容闭合基线（R817，Run191，2026-12-15）

Run191 [`49322269116`](https://github.com/enjay-s/XDuckDB/actions/runs/49322269116) 绑定 `aeb20acb1df534446b4b6c3667d0c3ab8de40494`，五个 Job 均成功，结果为 `PASS_RUN191_ARTIFACT_SEMANTIC_SCOPE`。该基线保留完整 Artifact、QueryId、镜像和供应链证据，结论只绑定 `aeb20ac`，不能迁移给 Run208。

## 历史内容闭合基线（R757，Run182，2026-12-14）

最新已读回并完成四件 Artifact 严格语义闭合、同时包含新增源码隐私 Gate 的身份是 [`769db7bd8030a4c24ba2b9fc5449b07952551b63`](https://github.com/enjay-s/XDuckDB/commit/769db7bd8030a4c24ba2b9fc5449b07952551b63)，标题为 `Add source privacy gate to supply chain CI`。Run182 [`49219825537`](https://github.com/enjay-s/XDuckDB/actions/runs/49219825537) 于 2026-12-14T13:58:13+08:00 读回终态成功，五个 Job 均成功。冻结页面直接展示总时长 `27m 59s`，Job 耗时为 `supply-chain` 24s、`test` 30m 40s、`native-compose` 20m 32s、`final-image-supply-chain` 20m 59s、`java-reference` 1m 18s。冻结终态页 SHA256 为 `f649d7197508a2b05e550ff5455705c99933f68c5fd19765cf4f1696e056a6bd`。

| Run182 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16721040024` | `00a54c6d6530b67b5f52434afcf2d65bb6272f0720da4f202cbf031322b0d908` | QueryId `20261214_053106_00005_83she`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16721427859` | `e592a7aa232dd42e483f64de7305d6d384a559f04a32ec175bf4d50eaf0b749b` | `worker_source_commit=769db7b`、`worker_source_dirty=false`，image ID `sha256:3f199a66e5adb42ef4cf2318b0baa85b7441e7147481ad2231e8db4aabbf292f`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `6878f15224d54a1582f6ebe7b8f9dd16c7d90cf4f91b1cd5fc918be6baef1083`，包内文件复算一致。Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16721767476` | `7f2daa6e30f9b38c585fe1ad304198ffb072a0f86b7afa38c01721c54de25fb8` | `worker_source_commit=769db7b`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16721402594` | `ade71f4cdce69a44737efcbd8dd9019424f098d14a6b0a9986bdd37afaaf368d` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、3 个 LIMIT 合同通过，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R757 引用的 Run182 复算结果为 `ERROR_COUNT=0`、`PASS_RUN182_ARTIFACT_SEMANTIC_SCOPE`。Run182 是 `769db7b` 隐私门禁提交自身的公开 CI，没有迁移 Run181 或 Run180 的结论。新增隐私步骤 `阻断公开源码中的凭据与个人目录` 在真实 GitHub Runner 成功。S3 Worker-loss 原查询 `20261214_055158_00041_a2jts` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.402s`，恢复 QueryId `20261214_055224_00071_a2jts` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `769db7b` / Run182 为 `PASS_LIMITED_SCOPE_RUN182_PUBLIC_CI_FOUR_ARTIFACT_PRIVACY_GATE_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑、Artifact 语义和有限隐私规则范围。镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run182 canonical 文档回写提交会产生新 SHA 和后续 Run，Run182 结论不能迁移给该文档提交或后续 Run。

## 相邻内容闭合基线（R756，Run181，2026-12-14）

该相邻基线已读回并完成四件 Artifact 严格语义闭合，身份是 [`7bb07a4e6ab608bd987d805bfcf90fe578a0107d`](https://github.com/enjay-s/XDuckDB/commit/7bb07a4e6ab608bd987d805bfcf90fe578a0107d)，标题为 `docs: Record Run180 artifact closeout`。Run181 [`49215081180`](https://github.com/enjay-s/XDuckDB/actions/runs/49215081180) 五个 Job 均成功，总时长 `27m 50s`，终态页 SHA256 为 `2adc2998b93113b4ea71accb54434d247fef6963d31839f074a28d491c9fc843`。Reference Artifact `16718199417`、main/test Artifact `16720400273`、native-compose Artifact `16719093063`、final-image Artifact `16719671160` 均通过 digest、ZIP 完整性、identity 与语义复算，结果为 `PASS_RUN181_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `7bb07a4`，不能迁移给 `769db7b`、Run182 或后续文档提交。

## 相邻内容闭合基线（R755，Run180，2026-12-14）

该相邻基线已读回并完成四件 Artifact 严格语义闭合，身份是 [`b9dea3de253a8cc71b30abcc7b1b62ce5ec3d734`](https://github.com/enjay-s/XDuckDB/commit/b9dea3de253a8cc71b30abcc7b1b62ce5ec3d734)，标题为 `docs: Record Run179 artifact closeout`。Run180 [`49210131719`](https://github.com/enjay-s/XDuckDB/actions/runs/49210131719) 五个 Job 均成功，总时长 `36m 22s`，终态页 SHA256 为 `23cf0c77f3654e52f3a6466d2858ffdb2fbda701c62cfcfd48d50e694ce7d51d`。Reference Artifact `16715968579`、main/test Artifact `16718276106`、native-compose Artifact `16717466824`、final-image Artifact `16717686660` 均通过 digest、ZIP 完整性、identity 与语义复算，结果为 `PASS_RUN180_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `b9dea3d`，不能迁移给 `7bb07a4`、`769db7b`、Run181、Run182 或后续文档提交。

## 相邻内容闭合基线（R754，Run179，2026-12-14）

该相邻基线已读回并完成四件 Artifact 严格语义闭合，身份是 [`4ab69d09e48fc06e412f014614960d754055a7a1`](https://github.com/enjay-s/XDuckDB/commit/4ab69d09e48fc06e412f014614960d754055a7a1)，标题为 `docs: Record Run178 artifact closeout`。Run179 [`49206338337`](https://github.com/enjay-s/XDuckDB/actions/runs/49206338337) 五个 Job 均成功，总时长 `27m 50s`，终态页 SHA256 为 `7b01605778a67f6cb45b475fee3cb72eeda8062fe76b4a2bed774ad44f98dd86`。Reference Artifact `16714812851`、main/test Artifact `16716251223`、native-compose Artifact `16716350481`、final-image Artifact `16715053611` 均通过 digest、ZIP 完整性、identity 与语义复算，结果为 `PASS_RUN179_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `4ab69d0`，不能迁移给 `b9dea3d`、Run180 或后续文档提交。

## 相邻内容闭合基线（R753，Run178，2026-12-14）

该相邻基线已读回并完成四件 Artifact 严格语义闭合，身份是 [`20d80d083827700d7ed92f9a403806721ac8eaf5`](https://github.com/enjay-s/XDuckDB/commit/20d80d083827700d7ed92f9a403806721ac8eaf5)，标题为 `docs: Record Run177 artifact closeout`。Run178 [`49118871841`](https://github.com/enjay-s/XDuckDB/actions/runs/49118871841) 五个 Job 均成功，总时长 `31m 43s`，终态页 SHA256 为 `16c48e0da767e04160d6c8f8366d046338b7eabb80232a27bafa602b0414e53d`。Reference Artifact `16677829314`、main/test Artifact `16680020296`、native-compose Artifact `16679506410`、final-image Artifact `16678789474` 均通过 digest、ZIP 完整性、identity 与语义复算，结果为 `PASS_RUN178_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `20d80d0`，不能迁移给 `4ab69d0`、Run179 或后续文档提交。

## 相邻内容闭合基线（R675，Run177，2026-12-13）

该相邻基线已读回并完成四件 Artifact 严格语义闭合，身份是 [`781f09ab065638496a1e734d1fe14d9eda76cc37`](https://github.com/enjay-s/XDuckDB/commit/781f09ab065638496a1e734d1fe14d9eda76cc37)，标题为 `docs: Record Run176 artifact closeout`。Run177 [`49115475214`](https://github.com/enjay-s/XDuckDB/actions/runs/49115475214) 于 2026-12-13T21:56:36+08:00 读回终态成功，五个 Job 均成功，`aria_failed=0`、`aria_currently_running=0`，页面总时长 `28m 2s`。已提取 Job 耗时为 `supply-chain` 14s、`test` 27m 59s、`native-compose` 20m 6s、`final-image-supply-chain` 20m 1s、`java-reference` 1m 20s。冻结终态页 SHA256 为 `d4f9620b37d84da84fee4c9f2e8cbcf1b12f253faf1403f2b2bec00a184f525d`。

| Run177 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16677330048` | `03ab2fb3df8bc5d0b25efdf2e8ba25f775d2593712c73a9ff6e6b2e1f98cabf4` | QueryId `20261213_132937_00005_cv8pb`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16676964737` | `6df14bc67bf8141f83d9d48f7a55a359ab98fbe70030402a4fb59eab657cf663` | `worker_source_commit=781f09a`、`worker_source_dirty=false`，image ID `sha256:601e0ef3f4ce978ad78c1ff459a61a3a6893dfc7a1472dbf4e6d72bf162f2fa0`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `166f77f1570ccaef80c996ae550b6810c3f2cf90ab6e5291ab8cadb973c4dd78`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16677364990` | `a3d23009bed0875e600bc347b73719139d8350e775783c490f1d8f459fcc2f1f` | `worker_source_commit=781f09a`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16677267618` | `a34af160b8965ed467e3af440cce2c332fd1c6e9eb5ec9264b47a5abf9d4936c` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、3 个 LIMIT 合同通过，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R675 复算结果为 `ERROR_COUNT=0`、`PASS_RUN177_ARTIFACT_SEMANTIC_SCOPE`。Run177 是 `781f09a` 文档提交自身的公开 CI，没有迁移 Run176 或 Run175 的结论。S3 Worker-loss 原查询 `20261213_135031_00041_p3sjn` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.403s`，恢复 QueryId `20261213_135056_00071_p3sjn` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `781f09a` / Run177 为 `PASS_LIMITED_SCOPE_RUN177_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run177 文档回写提交会产生新 SHA 和后续 Run，Run177 结论不能迁移给该文档提交或后续 Run。

## 相邻内容闭合基线（R674，Run176，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`2527119495ee43d62d62a87c22b27bf5030c9626`](https://github.com/enjay-s/XDuckDB/commit/2527119495ee43d62d62a87c22b27bf5030c9626)，标题为 `docs: Record Run175 artifact closeout`。Run176 [`49111119361`](https://github.com/enjay-s/XDuckDB/actions/runs/49111119361) 于 2026-12-13T21:22:25+08:00 读回终态成功，五个 Job 均成功，`aria_failed=0`、`aria_currently_running=0`，页面总时长 `37m 32s`。已提取 Job 耗时为 `supply-chain` 16s、`test` 37m 28s、`native-compose` 26m 21s、`final-image-supply-chain` 25m 26s、`java-reference` 1m 16s。冻结终态页 SHA256 为 `96ba75650bad277113ae889893f2e185c34bc8909c60406fb25f3fbc18b1728e`。

| Run176 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16675520054` | `541c16da3e3a457949494351c94ab71a82a3d2b6eaeda9095a3d28c1966f0292` | QueryId `20261213_124550_00005_3pfxc`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16675667684` | `fc788f57a3a20bba84fae4699fab02fe92b5b36a2b2cc5824ba3bf0163057afd` | `worker_source_commit=2527119`、`worker_source_dirty=false`，image ID `sha256:794c15565b0270e3ffa451a1054a746585b3fab7dadb0246fce8964fdb1f8b10`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `550cc2c781eadbd8ea1d71b185bbcfd7cbee07ece8c77a35a9985a2f792a8d15`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16676870834` | `ebbe5d311fda4b92bbe507242421242127fd3f2ec5587a2201ed88ed1160e389` | `worker_source_commit=2527119`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16676006816` | `aecb6bdb5d3a8021c4dc25cc674d5d1b606535ecc5376a1645f47243ecfc87a9` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、3 个 LIMIT 合同通过，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R674 复算结果为 `ERROR_COUNT=0`、`PASS_RUN176_ARTIFACT_SEMANTIC_SCOPE`。Run176 是 `2527119` 文档提交自身的公开 CI，没有迁移 Run175 或 Run174 的结论。S3 Worker-loss 原查询 `20261213_131411_00040_ep4va` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.426s`，恢复 QueryId `20261213_131438_00072_ep4va` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `2527119` / Run176 为 `PASS_LIMITED_SCOPE_RUN176_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run176 文档回写提交会产生新 SHA 和后续 Run，Run176 结论不能迁移给该文档提交或后续 Run。

## 相邻内容闭合基线（R673，Run175，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`da6bbf31ef1673ba1430a7bc34a190ac13405d9f`](https://github.com/enjay-s/XDuckDB/commit/da6bbf31ef1673ba1430a7bc34a190ac13405d9f)，标题为 `docs: Record Run174 artifact closeout`。Run175 [`49107673998`](https://github.com/enjay-s/XDuckDB/actions/runs/49107673998) 于 2026-12-13T20:36:59+08:00 读回终态成功，五个 Job 均成功，`aria_failed=0`、`aria_currently_running=0`，页面总时长 `27m 35s`。已提取 Job 耗时为 `test` 27m 32s、`native-compose` 20m 31s、`final-image-supply-chain` 24m 57s、`java-reference` 1m 26s；`supply-chain` 终态成功，耗时未在结构化状态 JSON 中直接保留。冻结终态页 SHA256 为 `73369a0aadf3b1a3b82ad04ad4eeac49e7e3cdafb2efea9af41fe9d0046d2082`。

| Run175 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16673318605` | `defd85fa61b283b711481870a3324c896a0c1c44989140f61ff3fc764eb9982a` | QueryId `20261213_121003_00005_zdqwy`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16674557355` | `bfd70891f256d417b3defbad3431fa58a5591bfe80bf20d807254e29f9d039f6` | `worker_source_commit=da6bbf3`、`worker_source_dirty=false`，image ID `sha256:b2114f04c8d0360102cb6d84b0da5efa84f152716c0a492f9d945c9ed7fce063`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `197a6bf80c1381ae9c3e23792c85e9a1386f211f51360170f218b7aedd5786d1`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16674801063` | `2708009eb41b667e37b859af365c826781c5ff1099f00677c09120adda31fc75` | `worker_source_commit=da6bbf3`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16673933213` | `6fc13cc0b9cc668b5b68d02e9226bc6d09ec299ca056f7d7b18372666e16f0c6` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、3 个 LIMIT 合同通过，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R673 复算结果为 `ERROR_COUNT=0`、`PASS_RUN175_ARTIFACT_SEMANTIC_SCOPE`。Run175 是 `da6bbf3` 文档提交自身的公开 CI，没有迁移 Run174 或 Run173 的结论。S3 Worker-loss 原查询 `20261213_123002_00041_pfm7f` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.405s`，恢复 QueryId `20261213_123028_00072_pfm7f` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `da6bbf3` / Run175 为 `PASS_LIMITED_SCOPE_RUN175_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run175 文档回写提交会产生新 SHA 和后续 Run，Run175 结论不能迁移给该文档提交或后续 Run。

## 相邻内容闭合基线（R672，Run174，2026-12-13）

Run174 的相邻闭合身份是 [`0f971522896d554334cd22697745228fd9d5ac3d`](https://github.com/enjay-s/XDuckDB/commit/0f971522896d554334cd22697745228fd9d5ac3d)，标题为 `docs: Record Run173 artifact closeout`。Run174 [`49104383680`](https://github.com/enjay-s/XDuckDB/actions/runs/49104383680) 于 2026-12-13T20:02:26+08:00 读回终态成功，五个 Job 均成功，`aria_failed=0`、`aria_currently_running=0`，页面总时长 `28m 24s`，Job 耗时为 `supply-chain` 19s、`test` 28m 21s、`native-compose` 19m 46s、`final-image-supply-chain` 19m 1s、`java-reference` 1m 26s。冻结终态页 SHA256 为 `8d9eb657b23e0badd9f56ada60a1cb71ce862d8a91666f092563a9aeb186fe47`。

| Run174 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16672506023` | `1fb6a72167cfa1ef0ffc7a5cfac0d4f4db82673fd2f5a0c360759be844814a8c` | QueryId `20261213_113430_00005_tigns`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16672348388` | `2e93f08d2c75e0953bb23fa6dee433f54fd3d9b5258f15f335fbd0892d28ccd0` | `worker_source_commit=0f97152`、`worker_source_dirty=false`，image ID `sha256:36a6810d5d4cd01b6fac01e12b6f23bf0d0867dc785721bd8e6cd31e9b5139b4`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `b554d85e815665c4b4335deaaf31291cc1696e4a3297aa0710faec146db4b649`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16673167407` | `10a4365ff92af8133101220aa322ce07d6df974525a5232206e2312acb64eff6` | `worker_source_commit=0f97152`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16672757210` | `0c17f34c904d55004b67bdcbf7224fe8fadd06b45211d56e5da3c10b1f9a8610` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、3 个 LIMIT 合同通过，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R672 复算结果为 `ERROR_COUNT=0`、`PASS_RUN174_ARTIFACT_SEMANTIC_SCOPE`。Run174 是 `0f97152` 文档提交自身的公开 CI，没有迁移 Run173 或 Run172 的结论。S3 Worker-loss 原查询 `20261213_115536_00041_w2ziy` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.411s`，恢复 QueryId `20261213_115600_00070_w2ziy` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `0f97152` / Run174 为 `PASS_LIMITED_SCOPE_RUN174_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run174 文档回写提交会产生新 SHA 和后续 Run，Run174 结论不能迁移给该文档提交或后续 Run。

## 相邻内容闭合基线（R671，Run173，2026-12-13）

Run173 [`49100089127`](https://github.com/enjay-s/XDuckDB/actions/runs/49100089127) 绑定 [`5bd91626cc053fa98b97e801ee666ca77c58dd46`](https://github.com/enjay-s/XDuckDB/commit/5bd91626cc053fa98b97e801ee666ca77c58dd46)，标题为 `docs: Record Run172 artifact closeout`，于 2026-12-13T19:27:00+08:00 读回终态成功。五个 Job 均成功，`aria_failed=0`、`aria_currently_running=0`，页面总时长 `40m 8s`，Job 耗时为 `supply-chain` 18s、`test` 40m 4s、`native-compose` 19m 33s、`final-image-supply-chain` 20m 32s、`java-reference` 1m 15s。冻结终态页 SHA256 为 `134ba7d98a03152e40d2326f6e321f0f38db7b64fed41cbe5ec446f46194f1f1`。

| Run173 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16669864656` | `1f2e99265af98e50e0928de9be1a3144b38952e5b6cf81b307054d3bad8fdf31` | QueryId `20261213_104800_00007_e4fkk`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16670394169` | `3bd7ae7f064c7c936f60f86cf53e605a45b70f1ba456cb584b0095a04821a62c` | `worker_source_commit=5bd9162`、`worker_source_dirty=false`，image ID `sha256:180c16f6e46cf47475874a732b06d9ce018b176a34b8fb908349313ca8216745`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `64b4764620c91df4b5342cc6f600ebe12e1017c07416a7299179b3cd017b3f20`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16672056604` | `f3c5615461e648985a4b709726fe2bf6fb7f27c5745f58217f27d96642e37f26` | `worker_source_commit=5bd9162`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16671151824` | `2d86b5fc1ba160f90ceced75f0443513a302b1727c4a2d4a270326accb022ffa` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、3 个 LIMIT 合同通过，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R671 复算结果为 `ERROR_COUNT=0`、`PASS_RUN173_ARTIFACT_SEMANTIC_SCOPE`。Run173 是 `5bd9162` 文档提交自身的公开 CI，没有迁移 Run172 或 Run171 的结论。S3 Worker-loss 原查询 `20261213_111834_00040_46b9z` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.434s`，恢复 QueryId `20261213_111859_00067_46b9z` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Run173 结论不迁移给 `0f97152` 或 Run174。

## 相邻内容闭合基线（R670，Run172，2026-12-13）

Run172 [`49096401594`](https://github.com/enjay-s/XDuckDB/actions/runs/49096401594) 绑定 [`b67c6e899a87510ede8c38c0efe69448b1b8954d`](https://github.com/enjay-s/XDuckDB/commit/b67c6e899a87510ede8c38c0efe69448b1b8954d)，于 2026-12-13T18:40:06+08:00 读回终态成功，五个 Job 均成功，页面总时长 `32m 59s`，终态页 SHA256 `2319d5e7ce9c4e3153e20a298988ccf831ddb1b9cfa42c1a6990ae344e16facd`。四件 Artifact 均完成 digest、ZIP SHA256、ZIP 完整性、identity、严格语义、final image 和脱敏复算，结构化结果为 `ERROR_COUNT=0`、`PASS_RUN172_ARTIFACT_SEMANTIC_SCOPE`。Reference QueryId `20261213_100810_00005_jqut7` 两行相等；tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组零 mismatch，两个场景各 138 个 Task `FINISHED`；Native Compose `22/22 PASS`，双 Worker exit 0。Final image ID `sha256:1c1b851f733fc2403fcd075531523a5f4fc16f27c4588539c3e7f0b67590a7d8`，image tar SHA256 `d3a59d2ea9a58c2d8f311555598ee0458e4c7ac05be160082bdacd608a888cf2`，Critical/High `0`。Worker-loss 原查询 `20261213_103246_00040_sdwtp` 按合同失败，恢复查询 `20261213_103310_00066_sdwtp` 为 `6/6 FINISHED` 且 6 行匹配。Run172 是 `b67c6e8` 自身的公开 CI，结论不迁移给 `5bd9162` 或 Run173。

## 相邻内容闭合基线（R670，Run171，2026-12-13）

Run171 [`49095852050`](https://github.com/enjay-s/XDuckDB/actions/runs/49095852050) 绑定注释-only 提交 [`08ad5e1922c7b5caa7d80b8b5a1c4a80666895b3`](https://github.com/enjay-s/XDuckDB/commit/08ad5e1922c7b5caa7d80b8b5a1c4a80666895b3)，于 2026-12-13T18:28:46+08:00 读回终态成功，页面总时长 `26m 43s`，终态页 SHA256 `f2887d3f3fd7f399d86f8deed465ea563f6ae786b6da8cbb773f56ee75b8f012`。四件 Artifact 均完成 digest、ZIP SHA256、ZIP 完整性、identity、严格语义、final image 和脱敏复算，结构化结果为 `ERROR_COUNT=0`、`PASS_RUN171_ARTIFACT_SEMANTIC_SCOPE`。Reference QueryId `20261213_100227_00005_pk8t4` 两行相等；tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组零 mismatch，两个场景各 138 个 Task `FINISHED`；Native Compose `22/22 PASS`，双 Worker exit 0。Final image ID `sha256:d46c276bb1ee89ff45b130bb84004e80034f2312128ab819969bb2e5c34d91cb`，image tar SHA256 `29ff61472335e7b28fbe73aaf936d441fa743d91174c3f0e7c4443ff73cdf6cd`，Critical/High `0`。Worker-loss 原查询 `20261213_102212_00041_8mvvw` 按合同失败，恢复查询 `20261213_102239_00073_8mvvw` 为 `6/6 FINISHED` 且 6 行匹配。Run171 是 `08ad5e1` 自身的公开 CI，结论不迁移给 `b67c6e8` 或 Run172。

## 相邻内容闭合基线（R669，Run169，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`195e5d0b0680d4efe2ed0f3c9b901afe850682b9`](https://github.com/enjay-s/XDuckDB/commit/195e5d0b0680d4efe2ed0f3c9b901afe850682b9)，标题为 `docs: Record Run168 artifact closeout`。该提交只更新四个 canonical 文档和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run169 [`49088492585`](https://github.com/enjay-s/XDuckDB/actions/runs/49088492585) 于 2026-12-13T17:21:30+08:00 读回终态成功，五个 Job 均成功，页面总时长 `38m 40s`，Job 耗时为 `supply-chain` 18s、`test` 38m 37s、`native-compose` 22m 24s、`final-image-supply-chain` 23m 57s、`java-reference` 1m 15s。冻结终态页 SHA256 为 `37d6a8063324c123905347d68deeb7e74c751f99edd52e03644d30c287845851`。

| Run169 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16664814933` | `c3c6a4bcc2f232c0c1d85166bb227b5d13b8e5ed57cac0236e7fe8eb192edbe2` | QueryId `20261213_084316_00005_jwx6v`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16666292720` | `89c11adff26fd8f094c439d4f424a00f4517a50602841e57e0ce30f444fd9815` | `worker_source_commit=195e5d0`、`worker_source_dirty=false`，image ID `sha256:08162163895a631cf8491261e05b363f1675fb3d3e44c39cb8a7bade6f090af2`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `0287d1d175aa95683c8a2b166b7abe546190a8ea8a8c5b2c22d65fd02f5db454`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16666921755` | `32d8258e174f0564d5c75edae7f02fd6b6055ea6919105ea13994aaed2e441c4` | `worker_source_commit=195e5d0`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16665982699` | `d67fd0f39fe16c1d927c7ad2cdecca6415159f86fe07677e7c85f4a0bc4a29b0` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、LIMIT `3/3 PASS`，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN169_ARTIFACT_SEMANTIC_SCOPE`。Run169 是 `195e5d0` 文档提交自身的公开 CI，没有迁移 Run168 的结论。S3 Worker-loss 原查询 `20261213_091232_00040_ddt24` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.441s`，恢复 QueryId `20261213_091258_00070_ddt24` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `195e5d0` / Run169 为 `PASS_LIMITED_SCOPE_RUN169_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run169 文档回写提交会产生新 SHA 和后续 Run，Run169 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R669，Run168，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`7939ffa334c69c82274e6d1af6ff6c75a5a96a9c`](https://github.com/enjay-s/XDuckDB/commit/7939ffa334c69c82274e6d1af6ff6c75a5a96a9c)，标题为 `docs: Record Run167 artifact closeout`。该提交只更新四个 canonical 文档和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run168 [`49084682050`](https://github.com/enjay-s/XDuckDB/actions/runs/49084682050) 于 2026-12-13T16:37:15+08:00 读回终态成功，五个 Job 均成功，页面总时长 `36m 29s`，Job 耗时为 `supply-chain` 25s、`test` 36m 27s、`native-compose` 26m 31s、`final-image-supply-chain` 18m 41s、`java-reference` 1m 26s。冻结终态页 SHA256 为 `7b61491a549b40d5f7d46d466f40ea220f86cd93cbe549118c8f964042345fad`。

| Run168 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16663369078` | `cde73807df17a4ca1301114306f0334d533b05686e5c045cb192c92fdf6b6c05` | QueryId `20261213_080119_00007_zd48e`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16664127480` | `ba3264b68f498f5339b0614606d82dbd10cdd5cd45b0c1bbca07f6dc5b0c1837` | `worker_source_commit=7939ffa`、`worker_source_dirty=false`，image ID `sha256:d930ce4aea385a6b25b128f4a019926b94705b2ad9f15f853b0a3f342a3d4352`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `ae7fd8435d292fb47969e3a518d19e9561d755c17cc1fbea62a28b06b01b0ece`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16665052156` | `6913e1ffa624522cd45e7bd93a1aa2380517705427eaa500a49b74a56fa19d42` | `worker_source_commit=7939ffa`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16664289352` | `7a92d3d01761c0c405d922a2f14a541a50bba3ebf584ed187564fe6d7a859301` | TPC-H `22/22 PASS`、8 张 snapshot 表、15 组行多重集比较通过、LIMIT `3/3 PASS`，写操作拒绝为 `PERMISSION_DENIED`，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN168_ARTIFACT_SEMANTIC_SCOPE`。Run168 是 `7939ffa` 文档提交自身的公开 CI，没有迁移 Run167 的结论。S3 Worker-loss 原查询 `20261213_082832_00040_eaqdf` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.419s`，恢复 QueryId `20261213_082858_00071_eaqdf` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `7939ffa` / Run168 为 `PASS_LIMITED_SCOPE_RUN168_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run168 文档回写提交会产生新 SHA 和后续 Run，Run168 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R669，Run167，2026-12-13）

相邻严格闭合身份是 [`f0aa66437c46c77ca6f1cbc4bdec0a7ac0d9625a`](https://github.com/enjay-s/XDuckDB/commit/f0aa66437c46c77ca6f1cbc4bdec0a7ac0d9625a)，标题为 `docs: Record Run166 artifact closeout`。该提交只更新四个 canonical 文档和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run167 [`49081725788`](https://github.com/enjay-s/XDuckDB/actions/runs/49081725788) 于 2026-12-13 15:53:42 CST 读回终态成功，五个 Job 均成功，页面总时长 `27m 11s`，Job 耗时为 `supply-chain` 20s、`test` 27m 7s、`native-compose` 17m 32s、`final-image-supply-chain` 21m 13s、`java-reference` 1m 16s。冻结终态页 SHA256 为 `0157093b9ec44bb5850fd3ab1c640e59551898abdf7d82f6543e9bc8497b7ad7`。

| Run167 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16662627501` | `6c2af7c08e4c904d257f3b8b48156570677094bf45ec402322e231092424f00a` | QueryId `20261213_072649_00005_5n34h`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16662239711` | `acff0efd4d47bf334db2da8590eeda0a9f54cc5009368583e616ebe4f7d17aa3` | `worker_source_commit=f0aa664`、`worker_source_dirty=false`，image ID `sha256:04a01f63e8ce00631ab1c3da0dade122d6d5219bf61ac7e8d37b2903563a0492`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `c5289328f34a19262276af2ae8b6fec1f03341e0e3cdb46a8b522c345b3218d4`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16663302973` | `bcfc078f6477e420fc0b9f94dcb05d552137fa9253ba3d8d1f289cc9229fa32d` | `worker_source_commit=f0aa664`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16662887843` | `8f18095b69a848ddb90d8eb2ca2dfa043e923e652c8426132ae594afee3d6800` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN167_ARTIFACT_SEMANTIC_SCOPE`。Run167 是 `f0aa664` 文档提交自身的公开 CI，没有迁移 Run166 的结论。S3 Worker-loss 原查询 `20261213_074700_00041_gqqp9` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.406s`，恢复 QueryId `20261213_074726_00073_gqqp9` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `f0aa664` / Run167 为 `PASS_LIMITED_SCOPE_RUN167_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run167 文档回写提交会产生新 SHA 和后续 Run，Run167 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R669，Run166，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`0af2837ea9afdc1915df2da769535aeaf7485cf8`](https://github.com/enjay-s/XDuckDB/commit/0af2837ea9afdc1915df2da769535aeaf7485cf8)，标题为 `docs: Record Run165 artifact closeout`。该提交只更新四个 canonical 文档和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run166 [`49078802327`](https://github.com/enjay-s/XDuckDB/actions/runs/49078802327) 已读回终态成功，五个 Job 均成功，页面总时长 `27m 48s`，Job 耗时为 `supply-chain` 18s、`test` 27m 44s、`native-compose` 21m 45s、`final-image-supply-chain` 18m 42s、`java-reference` 1m 18s。冻结终态页 SHA256 为 `dd4088fea7630abb4682567ab79bcde4742ef02625d166cc92502326cce99ac5`。

| Run166 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16661577016` | `c4b5b355aab4bcd45ce38590392a75055d1472090cdea0163fff6ab5290dfacf` | QueryId `20261213_065301_00005_kbw96`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16660959294` | `aba97ee13e4921569de6f795a6531949daecbbe49565a2fb8f49291a0e117593` | `worker_source_commit=0af2837`、`worker_source_dirty=false`，image ID `sha256:51ca54bb1dffe7df0abc7effe38299f9a54fe8e4c759f3aeead9d5e1b59daf0c`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `e85360528ef3efd9c69d8a9caaaf290c060ab79dc662d630d7b581fb27f22a2c`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16662760748` | `97abed64e12434315d8c9f38377cb0f4dd44db2dd442917e567167100c87d4a6` | `worker_source_commit=0af2837`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16662281259` | `0926338498943972f60fd999f71bb2c74d93b7fb5007bfc327018d0a85d3c133` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN166_ARTIFACT_SEMANTIC_SCOPE`。Run166 是 `0af2837` 文档提交自身的公开 CI，没有迁移 Run165 的结论。S3 Worker-loss 原查询 `20261213_071335_00041_imqrw` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.405s`，恢复 QueryId `20261213_071401_00071_imqrw` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `0af2837` / Run166 为相邻严格闭合基线 `PASS_LIMITED_SCOPE_RUN166_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。Run167 已在 `f0aa664` 上独立复算，Run166 结论不迁移给 Run167 或后续文档提交。

## 相邻内容闭合基线（R669，Run165，2026-12-13）

相邻严格闭合身份是 [`5169ec30cf0aa127aab47144b55ac80bb44208f5`](https://github.com/enjay-s/XDuckDB/commit/5169ec30cf0aa127aab47144b55ac80bb44208f5)，标题为 `docs: Record Run164 artifact closeout`。该提交只更新四个 canonical 文档和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run165 [`49075926077`](https://github.com/enjay-s/XDuckDB/actions/runs/49075926077) 已读回终态成功，五个 Job 均成功，页面总时长 `27m 26s`，Job 耗时为 `supply-chain` 18s、`test` 27m 23s、`native-compose` 21m 3s、`final-image-supply-chain` 24m 19s、`java-reference` 1m 20s。冻结终态页 SHA256 为 `f7ed9beaceddb2c5d5bb11d25b1f3f18f4d171f2f716a02af1d1cff9775e29b7`。

| Run165 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16660525999` | `9587556b4a6177199eb5f4148f26503f6810df324eb32393b6678bf92e750927` | QueryId `20261213_061914_00005_cm3g5`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16661100690` | `cba223d1df3040a54b697968b95f6a0ff5bebac12f9c16a1dd830121e7d9a45e` | `worker_source_commit=5169ec3`、`worker_source_dirty=false`，image ID `sha256:ca54335581dc6edda130004138d631a4087ad42e91acb389e1a874054ed83eb6`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `a06042b3d99959a154dfe4346b71157ee897fd016a35d9c403ac31aaf6187b8c`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16660986270` | `5777321bd5321c6b250f42338a74733a542d26a2e5c78e0c4d47c2f7c602c3b7` | `worker_source_commit=5169ec3`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，两个差分场景各 138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16660632543` | `a1ae16361c73d1d948c7edbc7aca4aab1f4da535321ac2a8894c9bb43c08608e` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN165_ARTIFACT_SEMANTIC_SCOPE`。Run165 是 `5169ec3` 文档提交自身的公开 CI，没有迁移 Run164 的结论。S3 Worker-loss 原查询 `20261213_063936_00041_z7hvg` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.4s`，恢复 QueryId `20261213_064002_00072_z7hvg` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `5169ec3` / Run165 为相邻严格闭合基线 `PASS_LIMITED_SCOPE_RUN165_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run165 文档回写提交会产生新 SHA 和后续 Run，Run165 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R669，Run164，2026-12-13）
Run164 [`49072077791`](https://github.com/enjay-s/XDuckDB/actions/runs/49072077791) 绑定 [`3ec7c036f7d82bcd6b64ddea4226a341925f2b57`](https://github.com/enjay-s/XDuckDB/commit/3ec7c036f7d82bcd6b64ddea4226a341925f2b57)，五个 Job 全部成功，总时长 `37m 7s`，终态页 SHA256 `5afaff1bc8174c0864cb3ddbb3557a097bb8b75ab38dd42b81000e541b9d30eb`。四件 Artifact ID 为 reference `16657624167`、final-image `16659272028`、main/test `16659289419`、native-compose `16658639263`；ZIP SHA256 分别为 `9fbaa1ef…3f7`、`dc9c551e…5bfb`、`0719d71d…7b6be`、`5ae00dd3…cc1b`。语义复算 `ERROR_COUNT=0`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`、JDBC 39 组与 S3 40 组零 mismatch、138 Task FINISHED、Native Compose `22/22 PASS`；image ID `sha256:fb5c56cc…99142`，Critical/High 0。该身份仍保留为相邻严格闭合基线。


## 相邻内容闭合基线（R669，Run163，2026-12-13）

相邻严格闭合身份是 [`90aefb9b067ad02acf9f67d8e1a47525434e963f`](https://github.com/enjay-s/XDuckDB/commit/90aefb9b067ad02acf9f67d8e1a47525434e963f)，标题为 `docs: Record Run162 artifact closeout`。该提交只更新四个 canonical 文档和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run163 [`49068281737`](https://github.com/enjay-s/XDuckDB/actions/runs/49068281737) 已读回终态成功，五个 Job 均成功，页面总时长 `36m22s`，Job 耗时为 `supply-chain` 19s、`test` 36m18s、`native-compose` 21m51s、`final-image-supply-chain` 18m47s、`java-reference` 1m28s。冻结终态页 SHA256 为 `1400cca31c93c75cfde28ba348bc95bfd2e5ec520db8c658264f13a29e2a7852`。

| Run163 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16656019598` | `387685e982a4233c21d9d20fd927cd4b0c52ac5ad130fe1edd0eaf66fe90d509` | QueryId `20261213_044750_00007_e9h9s`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16657179683` | `146782e4867686c5c05538df0d50da190b505cc757494b784900084967ec42ea` | `worker_source_commit=90aefb9`、`worker_source_dirty=false`，image ID `sha256:5898d4a6e6854b277495832b4e2916d839c347ea19d3a245dfede8348d597f3a`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `bc7edfa1c25b110d9d9016496b3f0bbceeeb0b15b181f73bc35e619717ca0310`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16658177598` | `edf8c2c787719eabf6fec392700bf3c318d91e64f8692a4130fc3277f50e0cfc` | `worker_source_commit=90aefb9`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16658150137` | `ecda77dffb2464eb92de40e9dcaa5ce50e57a479d219155dfe3437c18fff0b58` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN163_ARTIFACT_SEMANTIC_SCOPE`。Run163 在 Run162 已闭合的文档身份之后，继续以 `90aefb9` 的文档提交身份验证同一份产品源码行为。S3 Worker-loss 原查询 `20261213_051454_00040_x9t5q` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.424s`，恢复 QueryId `20261213_051521_00072_x9t5q` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `90aefb9` / Run163 为 `PASS_LIMITED_SCOPE_RUN163_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run163 文档回写提交会产生新 SHA 和后续 Run，Run163 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R669，Run162，2026-12-13）

相邻严格闭合身份是 [`f674f9d609c4314e18bed10f49b015e113e35e22`](https://github.com/enjay-s/XDuckDB/commit/f674f9d609c4314e18bed10f49b015e113e35e22)，标题为 `docs: Clarify Run159 adjacent baseline`。该提交只更新 `docs/dependency-manifest.json` 的相邻基线表述，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run162 [`49065147645`](https://github.com/enjay-s/XDuckDB/actions/runs/49065147645) 已读回终态成功，五个 Job 均成功，页面总时长 `29m14s`，Job 耗时为 `supply-chain` 18s、`test` 29m12s、`native-compose` 22m18s、`final-image-supply-chain` 20m3s、`java-reference` 1m18s。冻结终态页 SHA256 为 `25eb4dff17ee1c079ab1dc20352ac44ad951d8a160eef4ba06b62c1e9d6b2a0c`。

| Run162 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16655910451` | `96a6658d8b8d377e8248ed22840de5e230cf843b8a6b833dd52343e60216a9a5` | QueryId `20261213_041026_00007_wda5w`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16655973929` | `6739168163e58edc114166736bdbf7f1fbaecc335536271a9b5428e406d06971` | `worker_source_commit=f674f9d`、`worker_source_dirty=false`，image ID `sha256:16fc1a4540009be4ac3280e322626af3a7dc1f072cde529d6282b8cbee368a25`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `25ef968f134155aa4a81f8b43369e8f4bf27971e1541f7359922a3fb8f2287fe`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16656313964` | `1882e162e8db9bfde1e44d363180733ade78998d6864993afa21250d83611f9b` | `worker_source_commit=f674f9d`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16656500708` | `0dd34709e51d03d42e1c796da42ffe298140dc016222b2b182f46f99ac295742` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN162_ARTIFACT_SEMANTIC_SCOPE`。S3 Worker-loss 原查询 `20261213_043214_00041_zx6w6` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.407s`，恢复 QueryId `20261213_043239_00070_zx6w6` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `f674f9d` / Run162 为 `PASS_LIMITED_SCOPE_RUN162_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它是 Run163 的相邻严格闭合基线；Run162 的结论只绑定 `f674f9d`，不能迁移给 `90aefb9` 或后续文档提交。

## 相邻内容闭合基线（R669，Run161，2026-12-13）

相邻严格闭合身份是 [`4de6dbe8fa5c0921054484e057320db4671f860e`](https://github.com/enjay-s/XDuckDB/commit/4de6dbe8fa5c0921054484e057320db4671f860e)，标题为 `docs: Record Run160 artifact closeout`。该提交只更新文档和机器清单，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run161 [`49063573250`](https://github.com/enjay-s/XDuckDB/actions/runs/49063573250) 已读回终态成功，五个 Job 均成功，页面总时长 `36m35s`，Job 耗时为 `supply-chain` 12s、`test` 36m32s、`native-compose` 26m39s、`final-image-supply-chain` 24m2s、`java-reference` 1m21s。冻结终态页 SHA256 为 `a1a36dae636fe821a3e8361c1c434b25fa6a3f336d952f4818429a5274af2838`。

| Run161 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16654274910` | `90105b98f5ba3ced61fcc928b11b781d4e69d8a46bb8d166791c64d91b451529` | QueryId `20261213_035150_00005_arfwh`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16655088701` | `be208b32628a98d480919cbb4920639d5efbf43c84097e8e5469059479d8044b` | `worker_source_commit=4de6dbe`、`worker_source_dirty=false`，image ID `sha256:9f70ccc2f9512b323ea73059762a154ee55611a091443b9b33c401f02747b9ad`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `7e8ea109685bdea85889f0525e2f262d29bbd30f8aef5f011f07e5a922ffc7e8`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16656212686` | `c0da020791ad7cbcd39c899cebcc12cec1de1025979b5b1491096df62f8edc93` | `worker_source_commit=4de6dbe`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16655193821` | `d122597960fd5dda73fb3811413d2b62c0f1f475713a0492b3216e8bce6855ad` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R669 复算结果为 `ERROR_COUNT=0`、`PASS_RUN161_ARTIFACT_SEMANTIC_SCOPE`。S3 Worker-loss 原查询 `20261213_041901_00040_4jb87` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.425s`，恢复 QueryId `20261213_041927_00072_4jb87` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `4de6dbe` / Run161 为 `PASS_LIMITED_SCOPE_RUN161_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它是 Run162 的相邻严格闭合基线；Run161 的结论只绑定 `4de6dbe`，不能迁移给 `f674f9d` 或后续文档提交。

## 当前内容闭合基线（R668，Run160，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`82f1ce95786c3361b21f67da5112bb8f325366b8`](https://github.com/enjay-s/XDuckDB/commit/82f1ce95786c3361b21f67da5112bb8f325366b8)，标题为 `docs: Record Run159 artifact closeout`。该提交只更新文档和机器清单，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run160 [`49060411785`](https://github.com/enjay-s/XDuckDB/actions/runs/49060411785) 已读回终态成功，五个 Job 均成功，页面总时长 `28m15s`，Job 耗时为 `supply-chain` 16s、`test` 26m47s、`native-compose` 28m12s、`final-image-supply-chain` 19m16s、`java-reference` 1m17s。冻结终态页 SHA256 为 `327289f2297734a3303942c1ffaac3ab93c7ff01321f505f3bb9376f6a0bcb9f`。

| Run160 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16654085071` | `9617fef807fa6ec8dae841613b9b74eea00e2f54593e85cda3bc21c89db9aac3` | QueryId `20261213_031444_00005_mztyv`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16654232512` | `1a9a75625106920be4c5c7a75d6fbcad584996055b5ebb0aabb43e01733064d9` | `worker_source_commit=82f1ce9`、`worker_source_dirty=false`，image ID `sha256:cbe65adc5561a5ff9811b497eeba60d9bcbc869106182fc4f11ab87e171cf88e`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `bb0a051e0ad2b1ec7bcd93558fbd3c22255b0e67b3e3d93d4692fb3565546859`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16654407266` | `5e6f2f96247e8b7ffcf68d1c95a4326b81f5a9e22c3ad6f1e72cbb5ef88e4cbe` | `worker_source_commit=82f1ce9`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16654298152` | `0654fdd9832212b4e9c838c8ab2f24a0fc6d3cd0182dd94fdcd0085662da3441` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R668 复算结果为 `ERROR_COUNT=0`、`PASS_RUN160_ARTIFACT_SEMANTIC_SCOPE`。Run160 在 Run159 已闭合的文档身份之后，继续以 `82f1ce9` 的文档提交身份验证同一份产品源码行为。S3 Worker-loss 原查询 `20261213_033439_00041_bnn8x` 失败 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.399s`，恢复 QueryId `20261213_033506_00074_bnn8x` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `82f1ce9` / Run160 为 `PASS_LIMITED_SCOPE_RUN160_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run160 文档回写提交会产生新 SHA 和后续 Run，Run160 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R667，Run159，2026-12-13）



相邻严格闭合身份是 [`bfc14e77c29b6dd0afcefb4a9e288dd6458fc869`](https://github.com/enjay-s/XDuckDB/commit/bfc14e77c29b6dd0afcefb4a9e288dd6458fc869)，标题为 `docs: Record Run158 artifact closeout`。该提交只更新文档和机器清单，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run159 [`49056565142`](https://github.com/enjay-s/XDuckDB/actions/runs/49056565142) 已读回终态成功，五个 Job 均成功，Run 墙钟 `30m52s`，Job 耗时为 `supply-chain` 21s、`test` 30m48s、`native-compose` 19m59s、`final-image-supply-chain` 18m34s、`java-reference` 1m25s。冻结终态页 SHA256 为 `1aeb147a2c29bb94c9c92fa3d685a4e374d649e24745556b77030c48230c4b3f`，11:06 CST 独立 live readback 页 SHA256 为 `9e4f5e1974ddbf7216877e6e04067af08dd537824eee1c596450e2e5b57da94b`。

| Run159 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16652320221` | `cd2d3a28dea64b4eb0a549611452dbac4527162175d03fa83518be46dfdeefd2` | QueryId `20261213_023024_00005_94tdj`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16651459861` | `52d8ca1b28b02a103e36b49fbda4de3347eaaca66865c0a5667acdf3aefdc8f3` | `worker_source_commit=bfc14e7`、`worker_source_dirty=false`，image ID `sha256:5d68c1729bea46d7f7a49852e648759bc56c5e89a0d33ccaa3e34ec3de74ce3d`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `37ba7d70f7374bffaf3d8ee5da144f8a270833d53e6a28a4627cb385728c28d0`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16652194442` | `442efdf9f217e7fdb43e0675dae222d58c2b8c4975848406b12daa508f5ffe97` | `worker_source_commit=bfc14e7`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16652224375` | `98915518d2a8b77700336a6ec724350c4a9149c131994ce3da966393457ecac5` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

R667 复算结果为 `ERROR_COUNT=0`、`PASS_RUN159_ARTIFACT_SEMANTIC_SCOPE`。Run159 在 Run158 已闭合的 Q21 修复身份之后，继续以 `bfc14e7` 的文档提交身份验证同一份产品源码行为。S3 Worker-loss 原查询 `20261213_025324_00041_hg756` 失败 `TOO_MANY_REQUESTS_FAILED`，恢复 QueryId `20261213_025350_00071_hg756` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `bfc14e7` / Run159 为 `PASS_LIMITED_SCOPE_RUN159_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run159 文档回写提交会产生新 SHA 和后续 Run，Run159 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R666，Run158，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`9fbaf297bc5f58e96e2ea6dad75631c6dd12b57e`](https://github.com/enjay-s/XDuckDB/commit/9fbaf297bc5f58e96e2ea6dad75631c6dd12b57e)，标题为 `Fix Run157 q21 partitioned unique-id join binding`。该提交修复 Run157 暴露的 `RIGHT + PARTITIONED + LOCAL HASH` UniqueId 形态；父提交 `091171e` 已记录 Run156 的 `LEFT + REPLICATED` 形态。Run158 [`49052057994`](https://github.com/enjay-s/XDuckDB/actions/runs/49052057994) 已读回终态成功，五个 Job 均成功，Run 墙钟 `30m44s`，Job 耗时为 `supply-chain` 18s、`test` 30m41s、`native-compose` 20m7s、`final-image-supply-chain` 25m53s、`java-reference` 1m21s。冻结终态页 SHA256 为 `e48b3efa4837f6a28bf94cbd3e38bfc5d2efef5ad9079ef8f434311781f0e23a`。

| Run158 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16649926310` | `422315941ff5f999f0c0fcccb56ca288248ec245a10ef416077bb330d1d3a0cc` | QueryId `20261213_013833_00005_acnx6`，2 行多重集相等。 |
| `trino-484-xduckdb-final-image-supply-chain` | `16650234665` | `31f86d93b21a130c9568150afaf56a3619073de71d35c5e4c4ef310094ebde4d` | `worker_source_commit=9fbaf29`、`worker_source_dirty=false`，image ID `sha256:306ccc15905af254d9bea282302d574aae922700567a8060ad8c60e47a9f57bc`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `c937c330b7fbdf53e71dbeeec1355c71a096d65362f18a78d716900e88713f97`，包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。 |
| `trino-484-xduckdb-iceberg` | `16650503909` | `176dc36ba377dbdcb789f1404a75f5dca437f8bfefab2ea5463d84735cf8c8de` | `worker_source_commit=9fbaf29`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，138 个 Task 全部 `FINISHED`。 |
| `trino-484-xduckdb-native-compose` | `16650278537` | `795c6551aca0e58b2897babc5b03c833fe52e4f5bc6f424517f331e775673dc3` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集和 LIMIT `3/3` 通过，双 Worker 退出码均为 0。 |

Q21 已在 Run158 精确身份上完成 Tiny 与 SF1 对账。Tiny Java QueryId `20261213_020325_00051_86i34` 与 Native QueryId `20261213_020325_00032_qja2k` 均返回 `Supplier#000000074, 9`。SF1 Java QueryId `20261213_020604_00059_ptvrw` 与 Native QueryId `20261213_020607_00032_9krd9` 均返回 100 行且多重集一致。该结果同时覆盖 Run156 的 `LEFT/REPLICATED` 与 Run157 的 `RIGHT/PARTITIONED` 修复链。

R666 复算结果为 `ERROR_COUNT=0`、`PASS_RUN158_ARTIFACT_SEMANTIC_SCOPE`。S3 Worker-loss 原查询 `20261213_020127_00041_p64db` 失败 `TOO_MANY_REQUESTS_FAILED`，恢复 QueryId `20261213_020151_00068_p64db` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。

因此 `9fbaf29` / Run158 为 `PASS_LIMITED_SCOPE_RUN158_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机、fixture/Compose 拓扑和 Artifact 语义范围；镜像 tar SHA 是 Artifact 内身份与包内文件一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run158 文档回写提交会产生新 SHA 和后续 Run，Run158 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R662，Run155，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`e983a7f9bb6b41347251e325d0513f891fa187a6`](https://github.com/enjay-s/XDuckDB/commit/e983a7f9bb6b41347251e325d0513f891fa187a6)，标题为 `docs: Record Run154 artifact closeout`。该提交只更新 `docs/compatibility.md`、`docs/release-readiness.md`、`docs/supply-chain.md` 和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run155 [`49032788355`](https://github.com/enjay-s/XDuckDB/actions/runs/49032788355) 已读回终态成功，总时长 `28m44s`，五个 Job 均成功：`supply-chain` `17s`、`test` `28m41s`、`native-compose` `27m51s`、`final-image-supply-chain` `18m55s`、`java-reference` `1m18s`。冻结终态页 SHA256 为 `c12086239614c21f005b3034f08d2519903fb7af0ad6a57a15afb9d21d27eda4`。

| Run155 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16642700738` | `f558a8c4c7497d48b4e5cbbd36aa9a2316f9986ee0faf872c9f08ab4394937e6` | `worker_source_commit=e983a7f`、`worker_source_dirty=false`，image ID `sha256:6ba6b0dad00d064ea5e5ed001b87b94ee902d85d3e11d152af2fe2a4a61605c1`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `7cbd860527655503739c7b839cca2fffd130785ddc116e41dab4a40dc031e7ee`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16642170377` | `dea8947e3412b749ff33322faa8b3eae325d0928b16500d947a7ad0243c99f22` | QueryId `20261212_221239_00005_e5a78`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16642767095` | `29814fe80a712e056b9a52b6714ef65d43433f04f820ceaa2c1893dba22ce0f3` | `worker_source_commit=e983a7f`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16643300728` | `1049a76c9817644b1fce935e9572835676c5d460b1931f135cbda047a78071a0` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R662 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN155_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_223408_00041_knhtt` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.404s`，恢复查询 `20261212_223433_00070_knhtt` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件（2 + 6 + 30 + 6），脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `e983a7f` / Run155 为 `PASS_LIMITED_SCOPE_RUN155_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run155 文档回写提交会产生新 SHA 和 Run156，Run155 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R661，Run154，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`28099bdc93a2456cbeb98edfb2e28bcf486834bf`](https://github.com/enjay-s/XDuckDB/commit/28099bdc93a2456cbeb98edfb2e28bcf486834bf)，标题为 `docs: Record Run153 artifact closeout`。该提交只更新 `docs/compatibility.md`、`docs/release-readiness.md`、`docs/supply-chain.md` 和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run154 [`49028285045`](https://github.com/enjay-s/XDuckDB/actions/runs/49028285045) 创建于 2026-12-13 05:26:14 CST，06:06 CST 读回终态成功，总时长 `39m41s`，五个 Job 均成功：`supply-chain` `18s`、`test` `39m37s`、`native-compose` `20m11s`、`final-image-supply-chain` `18m49s`、`java-reference` `1m15s`。冻结终态页 SHA256 为 `ea32bb266ccce83dd7cfe3781c9aedb6ec8ac593370181b4538fccc6def414b2`。

| Run154 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16641240015` | `577169960817e4a9d0d7afa59ec385d759eef6e5d0aca519e23a6007ae4c6fbc` | `worker_source_commit=28099bd`、`worker_source_dirty=false`，image ID `sha256:9d5cdf79f43bc699e8ac72bbf1c01c941a8d4c00c4137c5b6a46edcbd7bfb1e0`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `4d6ea4e9f2c1f9044fd31721f503409ddb001125fa7c7536971bf2958a533c09`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16640061132` | `48bfb245b1ac74beb20ab1a9d4a4fd975a95c256de46819c9c22ad2ead29db1b` | QueryId `20261212_212723_00005_qqqxm`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16640329769` | `593e3ad8cf60f806553f42159a238583bc1e5d93992f6ae361b97e72a632dac3` | `worker_source_commit=28099bd`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16640636882` | `91fb3904a0249552a6483eae138d3573677470947344dd61c68d3d86c8272d95` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R661 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN154_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_215717_00040_kj3ft` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.449s`，恢复查询 `20261212_215741_00066_kj3ft` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件（2 + 6 + 30 + 6），脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `28099bd` / Run154 为 `PASS_LIMITED_SCOPE_RUN154_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run154 文档回写提交会产生新 SHA 和 Run155，Run154 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R660，Run153，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`d1e5ed95f06c655241dd0481ddb4dc3a559dd3d4`](https://github.com/enjay-s/XDuckDB/commit/d1e5ed95f06c655241dd0481ddb4dc3a559dd3d4)，标题为 `docs: Record Run152 artifact closeout`。该提交只更新 `docs/compatibility.md`、`docs/release-readiness.md`、`docs/supply-chain.md` 和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run153 [`49024866113`](https://github.com/enjay-s/XDuckDB/actions/runs/49024866113) 创建于 2026-12-13 04:52:23 CST，05:19 CST 读回终态成功，总时长 `26m40s`，五个 Job 均成功：`supply-chain` `15s`、`test` `26m38s`、`native-compose` `20m11s`、`final-image-supply-chain` `24m10s`、`java-reference` `1m21s`。冻结终态页 SHA256 为 `5f8bbbf972c192b5abb3cffd831d2435f411ae572ead0f60fb46438b8e16547b`。

| Run153 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16639631673` | `be4a77f5bcf6dff9a9767f59b86e7c0f0e214d710edfb5cbb6b4ce2ac561832d` | `worker_source_commit=d1e5ed9`、`worker_source_dirty=false`，image ID `sha256:33498a9a279982be2aaab78d6580af188c68a032d29bc762e2e649ac910b96df`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `d5b4a3eafb8cb1b3758fbc02a6d6703bf795cce221705efe8cae8230730d739b`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16638487014` | `945fb60ee39c3f07eff119c83671064ac9cceeb50ff73824bc131cbda6f05b2d` | QueryId `20261212_205340_00005_ghswm`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16639387403` | `922531601c83c6e52ed38cbf2554088b3d518b7a19124914974cbd817ce3b4e3` | `worker_source_commit=d1e5ed9`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16639810149` | `f3bbfe5aed1fbdbb5514b25942663c6eb0811586db3f95e777b8ea750948dbe9` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R659 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN153_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_211319_00041_bqhm3` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.405s`，恢复查询 `20261212_211345_00073_bqhm3` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件（2 + 6 + 30 + 6），脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `d1e5ed9` / Run153 为 `PASS_LIMITED_SCOPE_RUN153_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。`28099bd` / Run154 已完成相邻精确闭合，Run153 结论不能迁移给 `28099bd`、Run154 或后续文档提交。

## 相邻内容闭合基线（R658，Run152，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`75e5bdece6d9812c6d036a291810383e7999806f`](https://github.com/enjay-s/XDuckDB/commit/75e5bdece6d9812c6d036a291810383e7999806f)，标题为 `docs: Record Run151 artifact closeout`。该提交只更新 `docs/compatibility.md`、`docs/release-readiness.md`、`docs/supply-chain.md` 和 `docs/dependency-manifest.json`，没有 `src/`、workflow、Dockerfile 或构建行为变化。Run152 [`49020627674`](https://github.com/enjay-s/XDuckDB/actions/runs/49020627674) 创建于 2026-12-13 04:10:43 CST，04:47 CST 读回终态成功，总时长 `36m5s`，五个 Job 均成功：`supply-chain` `12s`、`test` `36m1s`、`native-compose` `19m29s`、`final-image-supply-chain` `20m21s`、`java-reference` `1m18s`。冻结终态页 SHA256 为 `a70b585a6ee03ef284b081bb4ee4ea9e03926de853dfeb1b4d198e0f002d81c0`。

| Run152 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16636643908` | `870d7f84e259a7dc19fbfd8fde9a54084c7dfabd3f9bb323fb3861615d0827df` | `worker_source_commit=75e5bde`、`worker_source_dirty=false`，image ID `sha256:e4720a60a01dcd596cc4980f87736e9322465202b410c9b70537d2e0e9ac42ee`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `3d624db8152eaae45f2cf9f201e82ff1605c1b6240bdc9b768e3416937788afb`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16636970351` | `56af8d8e718a3cd973116cf55deaed2a6eb5133052ed27f763ad476196df5ff3` | QueryId `20261212_201155_00005_dm2cc`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16637333750` | `d8674630aa219cdafb653aa68dd89249d11c20b384fa3ea4afe952cd7b4808ce` | `worker_source_commit=75e5bde`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16637502251` | `6f90c35905592e62af9e4d7c6f11d0809eb08c23e96b162f011c86b5af15f465` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R658 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN152_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_203854_00040_jvc87` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.429s`，恢复查询 `20261212_203921_00072_jvc87` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `75e5bde` / Run152 为 `PASS_LIMITED_SCOPE_RUN152_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run152 文档回写提交会产生新 SHA 和新 Run，Run152 结论不能迁移给文档提交后的 Run。

## 相邻内容闭合基线（R657，Run151，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`a9b6820314119f8f998b5d4aa447b9d2341b021f`](https://github.com/enjay-s/XDuckDB/commit/a9b6820314119f8f998b5d4aa447b9d2341b021f)，标题为 `docs: Record Run150 artifact closeout`。该提交只把 Run150 严格证据回写到产品文档和机器清单，没有 `src/`、workflow 或构建行为变化。Run151 [`49016458860`](https://github.com/enjay-s/XDuckDB/actions/runs/49016458860) 创建于 2026-12-13 03:29:57 CST，总时长 `31m11s`，约 04:01 CST 终态成功，五个 Job 均成功：`supply-chain` `21s`、`test` `31m8s`、`native-compose` `22m2s`、`final-image-supply-chain` `18m31s`、`java-reference` `1m21s`。冻结终态页 SHA256 为 `7f1ce00a2c2d13398066a9e5b0d6a0a8e02dcb8036bc3d2fcbd04a781e747ef0`。

| Run151 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16635656724` | `163ae49b819a4010d2435bd6945798bed5cda92f240f8278b8b8724584a74e0b` | `worker_source_commit=a9b6820`、`worker_source_dirty=false`，image ID `sha256:bb49944fbb64f697f33cdb2d8ab0373f2c50ff384b7feb0e2ee38519b3c25aca`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `bd7b4f5c8503e5d468b4954973f72321567e008cf2b505de0e5df3b72b37475b`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16634587173` | `a6ecc7ac392023f38b467baba4c2e4359a905cfe45792a8cce59f9c9afc77756` | QueryId `20261212_193112_00005_nftgh`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16635638702` | `45cdfb65e76850c5bf96985eaa3c11271be80ac8208a8f1f04b4dc4246694179` | `worker_source_commit=a9b6820`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16635682949` | `6e2dcf17d1870ec4477779c81a0681335861059e72fee952ecfbffcdc97e1519` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R657 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN151_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_195428_00041_uibc7` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.417s`，恢复查询 `20261212_195452_00068_uibc7` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `a9b6820` / Run151 为 `PASS_LIMITED_SCOPE_RUN151_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run151 文档回写提交会产生新 SHA 和新 Run，Run151 结论不能迁移给文档提交后的 Run。

## 当前内容闭合基线（R656，Run150，2026-12-13）

Run150 已读回并完成四件 Artifact 严格语义闭合，身份是 [`5e1dfe5e980f0238c6f80d2937270339dca3c91d`](https://github.com/enjay-s/XDuckDB/commit/5e1dfe5e980f0238c6f80d2937270339dca3c91d)，标题为 `docs: Record Run149 artifact closeout`。该提交只把 Run149 严格证据回写到产品文档和机器清单，没有 `src/` 产品代码变化。Run150 [`49011717678`](https://github.com/enjay-s/XDuckDB/actions/runs/49011717678) 于 2026-12-13 03:20 CST 终态成功，总时长 `36m9s`，五个 Job 均成功：`supply-chain` `17s`、`test` `36m6s`、`native-compose` `26m51s`、`final-image-supply-chain` `18m26s`、`java-reference` `1m21s`。冻结终态页 SHA256 为 `339b956addf2f1ccf2cf1e4d0e71d748779d8860ebf5445c40aa4b8916c8ac8a`。

| Run150 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16633028508` | `ff907baa42452dd3833a3cb7e3fa78ba769dd461be300e2ebf84b5955ef54b36` | `worker_source_commit=5e1dfe5`、`worker_source_dirty=false`，image ID `sha256:7dea0e372c9c8ff5b55bf4c1f1ce5e5b907913b6aa631d0a4980b6f7adc09397`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `1d222b2a77513c094425521fd2a7f74a88589e5f4ff88379e9c496e1e44397e6`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16632796740` | `1064fcd78987302839881013c3591282c353d03811529e3c56704f579d6d8d1a` | QueryId `20261212_184447_00005_h62c6`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16634047449` | `26da42b02c7068e190ac424e5d8fb9dd95f346b05191ec0ae3fd506ca610d250` | `worker_source_commit=5e1dfe5`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16633103987` | `56794baee92e0d672f96a5b08925c81893434b8d4d77fd27aa54504c8852e3aa` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R656 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN150_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_191150_00040_qtt3k` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.432s`，恢复查询 `20261212_191213_00064_qtt3k` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `5e1dfe5` / Run150 为 `PASS_LIMITED_SCOPE_RUN150_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。Run150 结论不能迁移给 `a9b6820` / Run151 或后续文档提交。

## 相邻内容闭合基线（R652/R655，Run149，2026-12-13）

Run149 [`49007647920`](https://github.com/enjay-s/XDuckDB/actions/runs/49007647920) 绑定 [`3ed7a46b0033fe1f3ac3c43f647bf6f190834214`](https://github.com/enjay-s/XDuckDB/commit/3ed7a46b0033fe1f3ac3c43f647bf6f190834214)，标题为 `Pin GitHub Actions to commit SHAs`。该提交只加固 GitHub Actions 外部 Action 的完整 SHA 合同并扩展审计，没有 `src/` 产品代码变化。Run149 已冻结公开 HTML，五个 Job 均终态成功，`test` 时长 `29m10s`，`supply-chain` 时长 `19s`，`native-compose` 时长 `23m24s`，`final-image-supply-chain` 时长 `23m33s`，`java-reference` 时长 `1m20s`。冻结终态页 SHA256 为 `4663d6e2dbc0afb625b6f2ece76ec87088a971b0945b5d6021120946436f3cf6`。

| Run149 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16631682938` | `2d2c810b752979dd5aac2e135ac2be31b6c93ed3ebb7c955895d6575115f267b` | `worker_source_commit=3ed7a46`、`worker_source_dirty=false`，image ID `sha256:d780423e1ae9f7cf71fe7825e860531735a4e0042363a678ad1f1cce85584ed4`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `1e9b35d6f5aa90a5c120023ba16ddca1a5c3761ca7dfb6c24889f0c4d25f8b64`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16631385360` | `91e9d9a7dd93c9847f81408896fe2bcea7a8c6f328b24a38c909733e51c6772b` | QueryId `20261212_180539_00005_7xk35`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16631548722` | `b8cb62357a42dc61d123ac25beed0176caece966a6f424dd1f743fe303c1385d` | `worker_source_commit=3ed7a46`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16632007030` | `85788b00a28f19326f4b1f3b5907b36b5c7c6127385da1ed475df0d64ce3b9b7` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R652 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN149_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_182750_00041_3b6x9` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.417s`，恢复查询 `20261212_182813_00067_3b6x9` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，许可证与 provenance 裁决仍未闭合。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。R655 修正了两个 closeout 脚本从 Run148 复制后遗留的 `run_number=148` 标签；修正前后除 `run_number` 外语义字段完全一致，首次错误标签报告保留为 `*-initial-metadata-label-148.json`。

因此 `3ed7a46` / Run149 为 `PASS_LIMITED_SCOPE_RUN149_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。Run149 结论不能迁移给 `5e1dfe5` / Run150 或后续文档提交。

## 相邻内容闭合基线（R650，Run148，2026-12-13）

Run148 [`49004515472`](https://github.com/enjay-s/XDuckDB/actions/runs/49004515472) 绑定 [`1679e04ba2714cc4428fe988441ff40227891b9d`](https://github.com/enjay-s/XDuckDB/commit/1679e04ba2714cc4428fe988441ff40227891b9d)，标题为 `Document core execution helper contracts`。五个 Job 均终态成功，终态页 SHA256 为 `e8aa5fdb0d604c94bae39f789435848af0eff4853f787f7c0af7b5d3ee2fd6d6`，四件 Artifact 严格复算为 `ERROR_COUNT=0`、`PASS_RUN148_ARTIFACT_SEMANTIC_SCOPE`。该基线的 SPDX 为 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package；该统计只属于 Run148 镜像，不能与 Run149 的 2402/2915/84 混用。Run148 结论不能迁移给 Action SHA 加固提交 `3ed7a46` / Run149。

## 相邻内容闭合基线（R649，Run147，2026-12-13）

Run147 [`49003888600`](https://github.com/enjay-s/XDuckDB/actions/runs/49003888600) 绑定 [`788f83aeeb42988d715676685c6f66443dbf5480`](https://github.com/enjay-s/XDuckDB/commit/788f83aeeb42988d715676685c6f66443dbf5480)，标题为 `Document Run146 artifact closeout`。公开 HTML 五个 Job 均终态成功，`test` 时长 `28m29s`，`supply-chain` 时长 `23s`，`native-compose` 时长 `20m31s`，`final-image-supply-chain` 时长 `18m11s`，`java-reference` 时长 `1m24s`。冻结终态页 SHA256 为 `4ef20e897dca8c3d955c857d2fd4fdcf7c2bf35aca173e54a699edd96614e113`。

| Run147 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16630072229` | `81fbd2d159b4b8bcd042e62a7ad5d65380f1e6579bc84381364ea132c76d6649` | image ID `sha256:4cd39f726094175023f4ffca00e5fac7bc01cee3a4ad35f0a8558bd0dbcace3b`，image tar SHA256 `d906128d5b726bdd6f0a8b84baea0782214fca356d13848849390a90b320ac05`，Grype Critical/High `0`、37 个唯一 CVE |
| `trino-484-iceberg-reference` | `16629422885` | `9c9086dbce51f95bc31f31d130420b18f3b78b3dc3d1476e221be7eeed502f08` | QueryId `20261212_172905_00005_rp332`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16630951095` | `7f7174019647fe044b52dd8a1ba2727faf3e60af9545027e81fe4517ff227bbb` | tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组无 mismatch |
| `trino-484-xduckdb-native-compose` | `16630550657` | `3562cb8418a8c6f29d3e0cc70bb49308fbce30a852e5b0bedb9d689ef50d57f2` | TPC-H `22/22 PASS`，15 组行多重集通过，双 Worker 退出码均为 `0` |

R649 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN147_ARTIFACT_SEMANTIC_SCOPE`，全 Artifact 脱敏 `PASS`。该结论只绑定 `788f83a` / Run147，不能迁移给注释合同补强提交 `1679e04` / Run148 或 Action SHA 加固提交 `3ed7a46` / Run149。

## 相邻内容闭合基线（R648，Run146，2026-12-13）

R648 当时已读回并完成四件 Artifact 严格语义闭合的身份是 [`8558c6cc36464329a5a1facaefde55e1c49b6153`](https://github.com/enjay-s/XDuckDB/commit/8558c6cc36464329a5a1facaefde55e1c49b6153)，标题为 `Document Run145 artifact closeout`。Run146 [`48998970808`](https://github.com/enjay-s/XDuckDB/actions/runs/48998970808) 已冻结公开 HTML，五个 Job 均终态成功，`test` 时长 `38m23s`，`supply-chain` 时长 `25s`，`native-compose` 时长 `26m31s`，`final-image-supply-chain` 时长 `18m28s`，`java-reference` 时长 `1m21s`。冻结终态页 SHA256 为 `3efdb4b5ee5a096798645f8b8cb64149601769f7ae21077ce710f51137e3687b`。

| Run146 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16628440502` | `d9fb83925a73fa49e6c776c7b7bdb97320e8d925aead002c71a295072fbaa381` | `worker_source_commit=8558c6c`、`worker_source_dirty=false`，image ID `sha256:f1f467ad3efe053957bc1be46e1351d03c2ec626b02b54c5b10ea81e64a70109`。Artifact 内 `image-tar.sha256` 与 `identity.json` 记录均为 `64d46dec901cc1ac6ba600984021002fd413e3266f3ef7838c3d772933eb1640`，且包内文件复算一致；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16627068676` | `44527b319a1e71afadb54d384d9af39ca57ca54161b0c62f7eca00fa3e3b0a25` | QueryId `20261212_164136_00005_u7xis`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16628723000` | `bd0c57b91897a4396aad757609568b86cd35ffd980386e238a504042a4705943` | `worker_source_commit=8558c6c`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16628596258` | `7be03f02d59aa97186e2c0c72b11d1ad79335ca148cf3e311cdf93ef643f8729` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R648 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN146_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_171044_00040_wczbq` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.442s`，恢复查询 `20261212_171109_00069_wczbq` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2400 files、2913 relationships，其中 94 个 package 为 `NOASSERTION` license，许可证与 provenance 裁决仍未闭合。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `8558c6c` / Run146 为 `PASS_LIMITED_SCOPE_RUN146_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑；镜像 tar SHA 是 Artifact 内身份与包内文件的一致性证据，不等同于本轮在本机重新构建镜像。企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run146 文档回写提交会产生新 SHA 和 Run147，Run146 结论不能迁移给 Run147。

## 相邻内容闭合基线（R647，Run145，2026-12-13）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`1b4bd687b1ef30c61d87a0fb47739db83c019f9c`](https://github.com/enjay-s/XDuckDB/commit/1b4bd687b1ef30c61d87a0fb47739db83c019f9c)，标题为 `Document Run144 artifact closeout`。Run145 [`48995234854`](https://github.com/enjay-s/XDuckDB/actions/runs/48995234854) 已冻结公开 HTML，五个 Job 均终态成功，`test` 时长 `27m55s`，`supply-chain` 时长 `15s`，`native-compose` 时长 `25m9s`，`final-image-supply-chain` 时长 `19m5s`，`java-reference` 时长 `1m20s`。冻结终态页 SHA256 为 `e4afffd6d92c4b299038ca3a74cc6aef1e58932e01321ee473936eda075d6bb9`。

| Run145 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16626695752` | `adf7053c94fa120b69f8d9fa40494c8a1f0dba09358262cb4ec515a34ff8bfe3` | `worker_source_commit=1b4bd68`、`worker_source_dirty=false`，image ID `sha256:63732eb1baabe39430405276b40aa8625354addccd3d5ead107fabe9daa779c2`，image tar SHA256 `94ccd5cdc0cfc0338b53e21a4a13719cb9805fbbd3f56dff70141980e20d432a`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17` |
| `trino-484-iceberg-reference` | `16625113702` | `9c2ff073fb3dde18efe8e8a9b6218fe8951ce4f66b64f35a0b92c361c674dfac` | QueryId `20261212_160528_00005_f6umh`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16625958838` | `e262526047731432b5942e66993c382d9cb4f71d72192a80cbc72a631cbdd8ca` | `worker_source_commit=1b4bd68`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16626776465` | `0d376bcdb6f0e2eef63710fe231bd019aaebdc4d3ef34652b3af5292736dc064` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R647 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN145_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_162614_00041_zib3z` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.409s`，恢复查询 `20261212_162640_00071_zib3z` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2400 files、2913 relationships，其中 94 个 package 为 `NOASSERTION` license，许可证与 provenance 裁决仍未闭合。Runtime fingerprints 读回 `xduckdb-local-worker`、`libduckdb.so` 和 `httpfs.duckdb_extension` 均与 Artifact 内记录一致。

因此 `1b4bd68` / Run145 为 `PASS_LIMITED_SCOPE_RUN145_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑，企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run145 文档回写提交会产生新 SHA 和 Run146，Run145 结论不能迁移给 Run146。

## 相邻内容闭合基线（R646，Run144，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`196292e6184c39958b90dd2611e264ff2a99dcf3`](https://github.com/enjay-s/XDuckDB/commit/196292e6184c39958b90dd2611e264ff2a99dcf3)，标题为 `Document Run143 artifact closeout`。Run144 [`48990591797`](https://github.com/enjay-s/XDuckDB/actions/runs/48990591797) 已冻结公开 HTML，五个 Job 均终态成功，`test` 时长 `37m56s`，`supply-chain` 时长 `16s`，`native-compose` 时长 `20m1s`，`final-image-supply-chain` 时长 `25m29s`，`java-reference` 时长 `1m19s`。冻结终态页 SHA256 为 `98f9a78e4bcfe0c1a5a498b20fbba997f148327c872c751439dbc5c9d6b129c7`。

| Run144 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16623529682` | `31ae113e5b908811b308282bc8c7dbab2a678b33cc2c876e6f9dd3c54ef968c2` | `worker_source_commit=196292e`、`worker_source_dirty=false`，image ID `sha256:4ef7ce187d7c198d6c265ab6ab296592cf93c46982476ee39e19acbd451c3596`，image tar SHA256 `47f988d1877fe7be3f74450326a47d12c6bae6cfae741a33ad0d15c97b6220db`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` |
| `trino-484-iceberg-reference` | `16623796679` | `f0c3774dcfa5bf8ff1b618c98d57e3baae1ca90295458dc5107c98b17a7b6e79` | QueryId `20261212_151938_00005_4pjph`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16624783806` | `d1b931d85dd4708c6d3ffe51cd435a7cde3fe2c80f5451b51b728a41a1505910` | `worker_source_commit=196292e`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16624272936` | `b99d83bdc697f70c9784590eb97fc33e1fd3ed5269065c5b82e45ef6d4fe524b` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R646 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN144_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_154818_00040_nph3v` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.438s`，恢复查询 `20261212_154845_00072_nph3v` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2400 files、2913 relationships，其中 94 个 package 为 `NOASSERTION` license，许可证与 provenance 裁决仍未闭合。

因此 `196292e` / Run144 为 `PASS_LIMITED_SCOPE_RUN144_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑，企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run144 文档回写提交会产生新 SHA 和 Run145，Run144 结论不能迁移给 Run145。

## 历史内容闭合基线（R645，Run143，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`438378f884dca60a31ce63deac1329f8cbd59ae3`](https://github.com/enjay-s/XDuckDB/commit/438378f884dca60a31ce63deac1329f8cbd59ae3)，标题为 `Document Run142 artifact closeout`。Run143 [`48986924950`](https://github.com/enjay-s/XDuckDB/actions/runs/48986924950) 已冻结公开 HTML，五个 Job 均终态成功，`test` 时长 `27m3s`，`supply-chain` 时长 `14s`，`native-compose` 时长 `22m7s`，`final-image-supply-chain` 时长 `19m16s`，`java-reference` 时长 `1m17s`。冻结终态页 SHA256 为 `ff6224bd325d27e539a5066cf887b6769f4d6b9ebdcdc20abd75471d4ed7a67d`。

| Run143 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16622383745` | `94567260c072b43e4aaeec266dc4a0cc6035ff19a263cc75bb7f1ff45cd28bba` | `worker_source_commit=438378f`、`worker_source_dirty=false`，image ID `sha256:4b5e630859ebb7d838ffac9127a1b799f5999b4771af7327b8ef3863a3442e59`，image tar SHA256 `44627822d3a07161a9d0f7d1e9581d4f03b3210fee1ca0ba72d9263d6a1e698a`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` |
| `trino-484-iceberg-reference` | `16621867510` | `e218c8d0fb446cd5cd7385e1f53e96b14e8f9344f9c94ad3e478f2699d02fd96` | QueryId `20261212_144307_00005_crk8b`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16623171234` | `f764230863c5ed4c42133dcbfb4bf12e1b092e5965b0eedb337f2a5eb60cc35a` | `worker_source_commit=438378f`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16622896456` | `46c84d55e43eb2e995d2b5ea004c3244c32d85609541199886200a80f64e8207` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R645 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN143_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_150319_00041_uum5h` 返回 `TOO_MANY_REQUESTS_FAILED`，失败耗时 `10.409s`，恢复查询 `20261212_150344_00071_uum5h` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2400 files、2913 relationships，其中 94 个 package 为 `NOASSERTION` license，许可证与 provenance 裁决仍未闭合。

因此 `438378f` / Run143 为 `PASS_LIMITED_SCOPE_RUN143_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑，企业生产替换保持 `PARTIAL_NO_GO`。本轮 Run143 文档回写提交会产生新 SHA 和 Run144，Run143 结论不能迁移给 Run144。

## 历史内容闭合基线（R644，Run142，2026-12-12）

Run142 / `4987d44d337c65c0b7ceaeb49f98718639385030` 保留为相邻严格闭合基线，标题为 `Document Run141 artifact closeout`。Run142 [`48983495165`](https://github.com/enjay-s/XDuckDB/actions/runs/48983495165) 已于 2026-12-12 22:34 CST 冻结公开 HTML，五个 Job 均终态成功，`test` 时长 `26m24s`，`supply-chain` 时长 `17s`，`native-compose` 时长 `22m04s`，`final-image-supply-chain` 时长 `23m15s`，`java-reference` 时长 `1m13s`。冻结终态页 SHA256 为 `4b0ca133b86ead25bfb7cc0ba8559be565b8227ec16277a27b3930d3f790cf07`。

| Run142 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16621153263` | `5d5dd3f4b6f149822418666b9f6151a761c371c4bc890119c1b9f0ebcf93be44` | `worker_source_commit=4987d44`、`worker_source_dirty=false`，image ID `sha256:e3591e09ad47c80c3bb21542aa900c77d2392e4953b31827e08410e07e5ca5c2`，image tar SHA256 `3c79033801dd73cdbd3bad773aa3ebe39787b7cbbd7b77d34bdc47eb9d78eaf6`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` |
| `trino-484-iceberg-reference` | `16620698231` | `217f9b01d6b9d7f9b8395b488b3cc4ccb5993b9401825159232780fe7c81e159` | QueryId `20261212_140805_00005_iard2`，2 行多重集相等，脱敏扫描未发现明文密钥或口令 |
| `trino-484-xduckdb-iceberg` | `16620964284` | `622ba64a85877d4c79aa8e63e42d84aaeeaa716c967d0df1efc50adbc3a63f47` | `worker_source_commit=4987d44`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16621890479` | `cd580b73d1789ec04078285f0d7fb6970e4fa705cbde64a20e6fd5ec94b7cf70` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |

R644 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN142_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_142739_00041_mikzd` 返回 `TOO_MANY_REQUESTS_FAILED`，耗时 `10.4s`，恢复查询 `20261212_142805_00072_mikzd` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，脱敏复扫均为 `PASS`。Final image 的 Syft SPDX-2.3 记录 95 packages、2400 files、2913 relationships，其中 94 个 package 为 `NOASSERTION` license，许可证与 provenance 裁决仍未闭合。

因此 `4987d44` / Run142 为 `PASS_LIMITED_SCOPE_RUN142_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。该结论只绑定 `4987d44` / Run142，不能迁移给 `438378f` / Run143 或后续提交。

## 相邻内容闭合基线（R643，Run141，2026-12-12）

Run141 / `959bf8a7e7ecc8b1b046bbbe8c88b5038e149fff` 是相邻严格闭合基线，标题为 `Document Run140 artifact closeout`。Run141 [`48979159024`](https://github.com/enjay-s/XDuckDB/actions/runs/48979159024) 五个 Job 均终态成功，`test` 时长 `36m3s`，冻结终态页 SHA256 为 `f5353d5db769c43f4ba98ebe235cf3a4cb71a84484ca9d1c278fb7e3c4e00cc6`。四件 Artifact ID 为 reference `16619315967`、final-image `16619034470`、main/test `16620386235`、native-compose `16619169627`；R643 复算为 `ERROR_COUNT=0`、`PASS_RUN141_ARTIFACT_SEMANTIC_SCOPE`。Reference QueryId 为 `20261212_132212_00005_7u2wz`，Worker-loss 恢复 QueryId 为 `20261212_134938_00063_gxzd5`。Final image ID 为 `sha256:250ed9b7…8b8d`，Critical/High 为 `0`。该结论只绑定 `959bf8a` / Run141，不能迁移给 `4987d44` / Run142 或后续提交。

## 相邻内容闭合基线（R641/R642，Run140，2026-12-12）

Run140 / `8c16c3463741b74bf82abbbfc5a10ad5ada55915` 是相邻严格闭合基线，标题为 `Document Run139 artifact closeout`。Run140 [`48975045916`](https://github.com/enjay-s/XDuckDB/actions/runs/48975045916) 五个 Job 均终态成功，`test` 时长 `35m41s`，冻结终态页 SHA256 为 `dbd968c8daf76b5ff241b5f466c22d17d91ea3d7848690a9c139e256262b4577`。四件 Artifact ID 为 reference `16616574236`、final-image `16617608439`、main/test `16618004783`、native-compose `16618042823`；R641 复算为 `ERROR_COUNT=0`、`PASS_RUN140_ARTIFACT_SEMANTIC_SCOPE`。Reference QueryId 为 `20261212_123822_00005_fp98r`，Worker-loss 恢复 QueryId 为 `20261212_130530_00065_64cbt`。Final image ID 为 `sha256:304edf3c…e57d9`，Critical/High 为 `0`。该结论只绑定 `8c16c34` / Run140，不能迁移给 `959bf8a` / Run141 或后续提交。

## 历史内容闭合基线（R639，Run139，2026-12-12）

Run139 / `98cd0971a0c7097c4361aa4ce0fcb3793c413a83` 是相邻严格闭合基线，标题为 `Enforce Python contract docstrings`。Run139 [`48970737869`](https://github.com/enjay-s/XDuckDB/actions/runs/48970737869) 五个 Job 均终态成功，冻结终态页 SHA256 为 `48bb4a8d4be681ad61e80df1f9648f34c4be6605edcf8a3133750ae4acfa05d7`。四件 Artifact ID 为 reference `16615680480`、final-image `16616276809`、main/test `16616886000`、native-compose `16615453797`；R639 复算为 `ERROR_COUNT=0`、`PASS_RUN139_ARTIFACT_SEMANTIC_SCOPE`。Reference QueryId 为 `20261212_115122_00005_xawdw`，Worker-loss 恢复 QueryId 为 `20261212_121947_00064_zamz4`。Final image ID 为 `sha256:a2b4f2ccb95a1f7b020f53152405068c2a6a5ccf416eebdd0464bd784cdd5f88`，Critical/High 为 `0`。该结论只绑定 `98cd097` / Run139，不能迁移给 `8c16c34` / Run140 或后续提交。

## 历史内容闭合基线（R639，Run138，2026-12-12）

Run138 / `0d6d5b37d168930a787fa34be170c395b97325d9` 是相邻严格闭合基线，标题为 `Document Run137 artifact closeout`。Run138 [`48970675963`](https://github.com/enjay-s/XDuckDB/actions/runs/48970675963) 五个 Job 均终态成功，冻结终态页 SHA256 为 `cc02d68dc84f6b19511e3a766e13c07e4c07a325f3433c257003fab55d8f3282`。四件 Artifact ID 为 reference `16615480391`、final-image `16615504226`、main/test `16616716670`、native-compose `16616556075`；R639 复算为 `ERROR_COUNT=0`、`PASS_RUN138_ARTIFACT_SEMANTIC_SCOPE`。Reference QueryId 为 `20261212_115042_00005_ym4w5`，Worker-loss 恢复 QueryId 为 `20261212_121832_00072_j5qcd`。Final image ID 为 `sha256:558dc0415224ebb2e9a961a42603083b64b41aeea6a653c37c76ffa95a2b5f9d`，Critical/High 为 `0`。该结论只绑定 `0d6d5b3` / Run138，不能迁移给 `98cd097` / Run139 或后续提交。

## 历史内容闭合基线（R632，Run137，2026-12-12）

Run137 / `77605aad25e5a7aec99cb7c8e16ee6eee8ecd7da` 保留为历史严格闭合基线。Run137 [`48966752706`](https://github.com/enjay-s/XDuckDB/actions/runs/48966752706) 于 2026-12-12 19:44 CST 冻结公开 HTML，五个 Job 全部成功，总时长 `36m34s`，终态页 SHA256 为 `ea85887776855332bd65cf8bf0a566b6911599ef7b046fd5ea68e5e926452125`。R632 完成四件 Artifact 严格语义复算，结果为 `ERROR_COUNT=0`、`PASS_RUN137_ARTIFACT_SEMANTIC_SCOPE`。

| Run137 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16614491203` | `d738e03b1619b151e1b7cce002b0e3df455b1e5a822b1b3c124a09b2b983eacf` | `worker_source_commit=77605aa`、`worker_source_dirty=false`，image ID `sha256:cf405a741cb29fcc0e33547a852ec6245b30b865f792272e29fe8850ba40db8e`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` |
| `trino-484-iceberg-reference` | `16613522569` | `c1db86d397c937357721fdb6580e52a34f2a5995f7545bc19a1a17dab842d86e` | QueryId `20261212_110737_00005_xu9tw`，2 行多重集相等 |
| `trino-484-xduckdb-iceberg` | `16614823520` | `1e55e47cde5c8dd7ee9af6ec3493ecb0ff260c7052860eff1c6fcf1088befe48` | `worker_source_commit=77605aa`、`dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |
| `trino-484-xduckdb-native-compose` | `16614896267` | `0cdbdff2210aa55d46b18261b4e6096e6bdb2f4edf7326828539128b2de5d97a` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集通过 |

Run137 结论只绑定 `77605aa` / Run137，不能迁移给 Run138、Run139 或后续提交。

## 上一内容闭合基线（R631，Run136，2026-12-12）

Run136 / `b5937be8998e5ffc876087bf411fea683fb96cad` 是相邻严格闭合基线，标题为 `Document Run135 artifact closeout`。Run136 [`48962225504`](https://github.com/enjay-s/XDuckDB/actions/runs/48962225504) 已于 2026-12-12 18:55 CST 冻结公开 HTML，顶层状态为 `Success`，总时长 `35m20s`，五个 Job 全部成功；冻结终态页 SHA256 为 `832a01cd89768e94b7f2039f1b1ae0ca13f3dd014a7138e022e4a525764dd856`。

| Run136 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16611774517` | `7805a19cf4daa30fe5fad534b536f3f20d4d360c06fd59c5eced480c3fdf69a4` | `worker_source_commit=b5937be`、`dirty=false`，image ID `sha256:27bd89a3…88ab1`，Grype Critical/High `0`、37 个唯一 CVE |
| `trino-484-iceberg-reference` | `16611234650` | `c0e2de7ec70288651f96feae767bce547517bde7756407b81bd93d72923397e4` | QueryId `20261212_101742_00005_x87mn`，2 行多重集相等 |
| `trino-484-xduckdb-native-compose` | `16613115312` | `bed083e1389be44d67c02025aafdf451aa64c9c500715c753c5827058f8083e2` | TPC-H `22/22 PASS`、8 张 snapshot、15 组行多重集通过 |
| `trino-484-xduckdb-iceberg` | `16612787285` | `429a65d42027a9f46dad4a9b89841b35979d66c6f0d61853dddb42c89a251da4` | tiny/SF1 TPC-H `22/22 PASS`、并发 `32/32 PASS` |

R631 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN136_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `b5937be` / Run136，不能迁移给 `77605aa` / Run137 或后续提交。

## 上一内容闭合基线（R630，Run135，2026-12-12）

Run135 / `8d36220d4da6faddd0f555ae3edf7fa2dda33bab` 是相邻严格闭合基线，标题为 `Document Run134 artifact closeout`。Run135 [`48958274492`](https://github.com/enjay-s/XDuckDB/actions/runs/48958274492) 已于 2026-12-12 18:11 CST 独立抓取公开 HTML 并冻结，顶层状态为 `Success`，总时长 `37m38s`，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 的 `data-concluded` 均为 `true` 且图标标签均为 `completed successfully`。冻结终态页 SHA256 为 `f645c12aef7c4f8e477930d67453bb1de936fa3dea22a3435b1390c13ac8bd0d`，页面字节数为 `190024`；结构化顶层读回已单独固化在证据目录 `run135-terminal-readback.json`。

| Run135 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16610812617` | `c747d7f0e8eedc4a4130b8c7844d4126156d11338f897b64c30af9d6d74266ee` | `worker_source_commit=8d36220`、`worker_source_dirty=false`，image ID `sha256:874d6c8eb4007fad3d86f9f32de8bc581518ae326045e36bc79f51c4706cdd1f`，image tar SHA256 `1c4c01f114689887b8de9d4b5d72781669f9b01503878481c62842762873e754`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` |
| `trino-484-iceberg-reference` | `16609763968` | `bf937279435c8201bdf35780aa68f831c2543978411a16421dd646c4d58b4eb7` | QueryId `20261212_093414_00005_wvv9p`，2 行多重集相等，日志为 `jdbc.password=[REDACTED_SECRET]` |
| `trino-484-xduckdb-native-compose` | `16610782865` | `6bb9b6b1a8028a38d8914e5fceb90b49e198aa62790b87688e0ea38fbb0904dc` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |
| `trino-484-xduckdb-iceberg` | `16610977551` | `e18bc849cffeee01194f93129e01bfded3297b16bcd00f7ab7d9d01680129f56` | `worker_source_commit=8d36220`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |

R630 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN135_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_100226_00040_u96v5` 返回 `TOO_MANY_REQUESTS_FAILED`，恢复查询 `20261212_100253_00071_u96v5` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，原始握手、私钥块、云 Access Key、明文口令、未脱敏 secret assignment 和 Bearer token 均为 `0` 命中。

因此 `8d36220` / Run135 保留为相邻严格闭合基线 `PASS_LIMITED_SCOPE_RUN135_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑，企业生产替换保持 `PARTIAL_NO_GO`；该结论不能迁移给 `b5937be` / Run136 或后续提交。

## 上一内容闭合基线（R629，Run134，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`989d20983d6ee4416db8d4292696b14354f8de07`](https://github.com/enjay-s/XDuckDB/commit/989d20983d6ee4416db8d4292696b14354f8de07)，标题为 `Document Run133 artifact closeout`。Run134 [`48954193513`](https://github.com/enjay-s/XDuckDB/actions/runs/48954193513) 已于 2026-12-12 17:26 CST 读回公开 HTML 终态 `Status Success`，总时长 36m58s，`supply-chain`、`test`、`native-compose`、`final-image-supply-chain`、`java-reference` 五个 Job 均为 `completed successfully`。冻结终态页 SHA256 为 `654ca2237adf957e58eabe6ece65f7902eb169e073a3b0e9ea037f92810f2a4b`；结构化顶层读回已单独固化，避免把下载脚本写入的合同字段误当成页面解析结果。reference、native-compose、main/test 与 final-image supply-chain 四件 Artifact 均已通过精确 Artifact ID 下载、ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和全 Artifact 脱敏复扫。

| Run134 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16608634806` | `37e9a903fa9ad7e91e55736c7d4cd847345ce27bdc3f3b2f433e6d000118ca95` | `worker_source_commit=989d209`、`worker_source_dirty=false`，image ID `sha256:a9440e0e8dde055a456f39d2c1e3277d04192638f90ff830bf6895d2f4301a88`，image tar SHA256 `c4770b1e653156565ab95191e56f2d13e07660e500e2540adc16d36ffcf95767`，Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` |
| `trino-484-iceberg-reference` | `16607689671` | `584c4016e8a51c22b30a14fe0c4672f585facd3c6bcf4ce231dea66306da6dd5` | QueryId `20261212_084915_00005_qa7dv`，2 行多重集相等，日志为 `jdbc.password=[REDACTED_SECRET]` |
| `trino-484-xduckdb-native-compose` | `16608419514` | `bb8dd77be29a81768438f680ecf258de4f2ea0b6f2c54f12bb50db57f0cb3e54` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`；`native-a`、`native-b` 退出码均为 `0` |
| `trino-484-xduckdb-iceberg` | `16609642550` | `5aa05a02695d7a1e2b239f7250d84b6452b5ba94aeca06d2f5a54a1bcf3f736b` | `worker_source_commit=989d209`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |

R629 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN134_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_091659_00040_7k9vp` 返回 `TOO_MANY_REQUESTS_FAILED`，恢复查询 `20261212_091726_00072_7k9vp` 为 `6/6 FINISHED` 且 6 行匹配。四件 Artifact 共扫描 44 个文本文件，原始握手、私钥块、云 Access Key、明文口令、未脱敏 secret assignment 和 Bearer token 均为 `0` 命中。

因此 `989d209` / Run134 保留为相邻严格闭合基线 `PASS_LIMITED_SCOPE_RUN134_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑，企业生产替换保持 `PARTIAL_NO_GO`；该结论不能迁移给 `8d36220` / Run135 或后续提交。

## 上一内容闭合基线（R628，Run133，2026-12-12）

Run133 / `b67824f85f422d732357dce4ea95f76036482a25` 已完成四件 Artifact 严格语义闭合，结果为 `ERROR_COUNT=0`、`PASS_RUN133_ARTIFACT_SEMANTIC_SCOPE`。Run133 五个 Job 全部成功，总时长 29m40s，reference QueryId 为 `20261212_080942_00005_t2nb8`，四件 Artifact ID 为 `16607041923`、`16607906708`、`16606874724` 和 `16607242872`。该基线修复了 Run132 reference 日志中的公开 fixture 弱口令问题；其结论只绑定 `b67824f` / Run133，不能迁移给 `989d209` / Run134 或后续提交。

## 上一内容闭合基线（R624，Run132，2026-12-12）

Run132 / `722b3ba6c051c1a80c0097ed6264442d73c5ed34` 已完成四件 Artifact 严格语义闭合，结果为 `ERROR_COUNT=0`。该基线保留为相邻历史证据，但 reference 日志包含公开 fixture 原始 JDBC 弱口令字面量，日志合同不合格；修复由 `b67824f` / Run133 验证，结论不能迁移给 Run133 或后续提交。

## 相邻 Job 成功观测（R622，Run131，2026-12-12）

Run131 / `8855b4122fcfd9186d861cff96647a6e76152844` 已读回五个 Job 成功、四件 Artifact 页面身份，reference Artifact 内容也已闭合；其余三件 Artifact 未下载复算。该 Run 只作为 Job/页面身份观测，不能升级为四件严格内容闭合。

## 上一内容闭合基线（R611，Run129，2026-12-12）

Run129 / `b563d4ef6a6de51b887ccf720e535778f2a89d94` 已由 R611 完成四件 Artifact 严格语义闭合，结果为 `ERROR_COUNT=0`、`PASS_RUN129_ARTIFACT_SEMANTIC_SCOPE`。该基线保留为相邻历史证据，不能迁移给 `b67824f` / Run133。

## 上一内容闭合基线（R608，Run128，2026-12-12）

Run128 / `6930ec8cbf0f6a21d3ea28aace9ff251b9cf4a55` 已由 R608 完成四件 Artifact 严格语义闭合，结果为 `ERROR_COUNT=0`、`PASS_RUN128_ARTIFACT_SEMANTIC_SCOPE`。该基线保留为相邻历史证据，不能迁移给 Run129 或 Run130。

## 上一内容闭合基线（R587/R589，Run127，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`a66cce009087ca71ee4f5f3c6135478a2708953b`](https://github.com/enjay-s/XDuckDB/commit/a66cce009087ca71ee4f5f3c6135478a2708953b)，标题为 `Document Run126 supply chain baseline`。Run127 [`48932265454`](https://github.com/enjay-s/XDuckDB/actions/runs/48932265454) 已于 2026-12-12 13:13:32 CST 读回 `completed / success`，总时长 29m37s，五个 Job 全部成功。四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和日志敏感模式复扫；R587/R589 复算为 `ERROR_COUNT=0`、`PASS_RUN127_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `a66cce0` / Run127，不能迁移给 `6930ec8` / Run128。

## 上一内容闭合基线（R586，Run126，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`f8272368cf61ff9bf26e877970f6f7e97fa4c226`](https://github.com/enjay-s/XDuckDB/commit/f8272368cf61ff9bf26e877970f6f7e97fa4c226)，标题为 `Document Run125 artifact closeout`。Run126 [`48928950985`](https://github.com/enjay-s/XDuckDB/actions/runs/48928950985) 已于 2026-12-12 12:36:13 CST 读回 `completed / success`，总时长 28m29s，五个 Job 全部成功。四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和日志敏感模式复扫；R586 复算为 `ERROR_COUNT=0`、`PASS_RUN126_ARTIFACT_SEMANTIC_SCOPE`。该结论只绑定 `f827236` / Run126，不能迁移给 `a66cce0` / Run127。

## 上一内容闭合基线（R585，Run125，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`278d378f5a930b9ad3f1b0f876648d619fcefa99`](https://github.com/enjay-s/XDuckDB/commit/278d378f5a930b9ad3f1b0f876648d619fcefa99)，标题为 `Document Run124 artifact closeout`。Run125 [`48925173772`](https://github.com/enjay-s/XDuckDB/actions/runs/48925173772) 已于 2026-12-12 11:59:18 CST 读回 `completed / success`，总时长 31m35s，五个 Job 全部成功。四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和日志敏感模式复扫。R585 复算为 `ERROR_COUNT=0`、`PASS_RUN125_ARTIFACT_SEMANTIC_SCOPE`；该结论只绑定 `278d378` / Run125，不能迁移给 `f827236` / Run126。

## 上一内容闭合基线（R584，Run124，2026-12-12）

最新已读回并完成四件 Artifact 严格语义闭合的身份是 [`cc55fb3f6f5895846fe3826561a84d8f2f7ba299`](https://github.com/enjay-s/XDuckDB/commit/cc55fb3f6f5895846fe3826561a84d8f2f7ba299)，标题为 `Document Run123 artifact closeout`。Run124 [`48921507695`](https://github.com/enjay-s/XDuckDB/actions/runs/48921507695) 已终态 `completed / success`，总时长 28m43s，五个 Job 全部成功。该 SHA 相对 Run123 闭合提交只修改三份 canonical Markdown；reference、native-compose、main/test 与 final-image supply-chain 四件 Artifact 均已通过精确 Artifact ID 下载、校验 ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和日志敏感模式复扫。

| Run124 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16594573178` | `6fa2b17919173fd4b3f122aa9cf3220b25dc070bc2b09839c613e44b5b9e376d` | `worker_source_commit=cc55fb3`、`worker_source_dirty=false`，image ID `sha256:e4da71c630dd0b33d7e9a7d18f9b684b2aade0736500713b7619c368c8ba1d8f`，image tar SHA256 `eb84ca9ba2d930bd43717ae275f6e8245202a7920a64a5a51f6ddae312dc7d78`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`，唯一漏洞 ID `38` |
| `trino-484-iceberg-reference` | `16593941526` | `e51828a9de2a3a9a7c8ce48818872f2130e736970f434b6bfc35bc744e167ab1` | QueryId `20261212_025056_00005_a9ruk`，2 行多重集相等 |
| `trino-484-xduckdb-native-compose` | `16594634373` | `c61bcc9e4ff499c37438b6b6a285a46428907eb3ef3626c6bce51375defa3634` | TPC-H `22/22 PASS`，8 张 snapshot 匹配，15 组行多重集通过，LIMIT `3/3`，双 Worker 退出码 `0` |
| `trino-484-xduckdb-iceberg` | `16593754527` | `26abc1caddd4e56cf0975684716fcfeb35c958da83413d304c3d28e73d1d5fb8` | `worker_source_commit=cc55fb3`、`dirty=false`，Trino `e2d50bb7…1d01`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |

R584 结构化复算为 `ERROR_COUNT=0`、`PASS_RUN124_ARTIFACT_SEMANTIC_SCOPE`。JDBC `39` 组、S3 `40` 组行多重集比较均无 mismatch，各 `138` 个 Task `FINISHED`；写操作均 `PERMISSION_DENIED`。Worker-loss 原查询 `20261212_031225_00041_wcz3b` 失败耗时 `10.407s`，恢复查询 `20261212_031249_00069_wcz3b` 为 `6/6 FINISHED` 且 6 行匹配。

因此 `cc55fb3` / Run124 为 `PASS_LIMITED_SCOPE_RUN124_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。它仍只覆盖公开 GitHub Actions 单宿主机和 fixture 拓扑，企业生产替换保持 `PARTIAL_NO_GO`。后续文档提交会产生新 SHA 和 Run125，Run124 结论不能迁移。

## 上一内容闭合基线（R583，Run123，2026-12-12）

[`84aadcb4f0173e36b222474beb7ee254036ee32b`](https://github.com/enjay-s/XDuckDB/commit/84aadcb4f0173e36b222474beb7ee254036ee32b) / Run123 [`48916743878`](https://github.com/enjay-s/XDuckDB/actions/runs/48916743878) 已终态 `completed / success`，总时长 34m7s，五个 Job 全部成功。四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和日志敏感模式复扫。

| Run123 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16592716019` | `569753487dbdeea3ed7b3b01ccb7561d010c894cf71f5f1f6f5ba26e8baec11a` | `worker_source_commit=84aadcb`、`worker_source_dirty=false`，image ID `sha256:d0e46d8c84512f4ca7eb0deb1abf4fd35a86f05046dee7560a55ec5f91b96d87`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2` |
| `trino-484-iceberg-reference` | `16590873776` | `e44dde22206bab7dba88f43a0fbba79e6de7704869728ef2ee4a54f4623d443b` | QueryId `20261212_020423_00005_wr9qb`，2 行多重集相等 |
| `trino-484-xduckdb-native-compose` | `16591677680` | `656c9fba311718fc732839276e6acce78d76e2929832288d338e4fe8f8840f23` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集通过 |
| `trino-484-xduckdb-iceberg` | `16593108316` | `b179734a84d2e890e6f436711f70f07a422bac422a3cc1aff56858baa3b4bac8` | `worker_source_commit=84aadcb`、`dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS` |

R583 复算 `ERROR_COUNT=0`、`PASS_RUN123_ARTIFACT_SEMANTIC_SCOPE`。该基线只绑定 `84aadcb` / Run123，不能迁移给 Run124 或后续提交。

## 上一内容闭合基线（R582，Run122，2026-12-12）

[`b6a60de3edb7a94d2ea6ee5b37605cc50c13fc14`](https://github.com/enjay-s/XDuckDB/commit/b6a60de3edb7a94d2ea6ee5b37605cc50c13fc14) / Run122 [`48912773663`](https://github.com/enjay-s/XDuckDB/actions/runs/48912773663) 已终态 `completed / success`，总时长 27m1s，五个 Job 全部成功。四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、ZIP 完整性、严格语义复算、final image checksum、Critical/High Grype gate 和日志敏感模式复扫。

| Run122 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16590489551` | `8db7b2a843926030220087de0891539be991264e6dc6ae582fff3e0f9c90f827` | `worker_source_commit=b6a60de`、`dirty=false`，image ID `sha256:2ea79cff6c15a61b6ccc7f5082e77d3b456078f2bfe66f84962388c331ef5892`，Grype Critical/High `0` |
| `trino-484-iceberg-reference` | `16590270309` | `637d0ae99799c50e0fc7b8cb7da922ae3c810bbf3cf5c41d3dda9e256019ca0c` | QueryId `20261212_012727_00005_9mpmp`，2 行多重集相等 |
| `trino-484-xduckdb-native-compose` | `16590237593` | `9d307c017c66f4500baeafb20ad1089ec8db15d382fa42c16608b02626d8f9e6` | TPC-H `22/22 PASS`，8 张 snapshot，15 组行多重集通过 |
| `trino-484-xduckdb-iceberg` | `16591275134` | `83f728048128d35d8c4d7cc72aed1ad78a7ebf2afe6fd583cbddbdbe81cba928` | tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS` |

R582 复算 `ERROR_COUNT=0`、`PASS_RUN122_ARTIFACT_SEMANTIC_SCOPE`。该基线只绑定 `b6a60de` / Run122，不能迁移给 Run123 或后续提交。

## 上一内容闭合基线（R580，Run121，2026-12-12）

`370a6db6509db2e4c1518329940495d9139fcaf9` / Run121 [`48908533984`](https://github.com/enjay-s/XDuckDB/actions/runs/48908533984) 已完成四件 Artifact 严格语义闭合：reference `16587841335`、main/test `16588259569`、native-compose `16588168165`、final-image `16588243675`；R580 复算 `ERROR_COUNT=0`，final image ID `sha256:267c3b3389a3ae5406ebacf47493f3c52cf297d352e62ede17191c7e927ef379`。该基线保留为历史证据，不能迁移给 Run122 或后续提交。

## 更早内容闭合基线（R579，Run120，2026-12-12）

`f749f6eb0ab19fd0a066215e631124fc48a8c682` / Run120 [`48903148725`](https://github.com/enjay-s/XDuckDB/actions/runs/48903148725) 已完成四件 Artifact 严格语义闭合：reference `16583978645`、main/test `16586239204`、native-compose `16585958012`、final-image `16586601719`；R579 复算 `ERROR_COUNT=0`，final image ID `sha256:b7b7d49a3319f39f5df7f2aca6e8edf767a247af92cf3840d0c8871c4330bb16`。该基线保留为历史证据，不能迁移给 Run121 或后续提交。

## 上一内容闭合基线（R578，Run119，2026-12-12）

`69b36387f3f3d6da6289ace5dcfa609bfbb30ca2` / Run119 [`48897971801`](https://github.com/enjay-s/XDuckDB/actions/runs/48897971801) 已完成五个 Job 全绿和四件 Artifact 严格语义闭合：reference `16581462160`、main/test `16584548686`、native-compose `16583501137`、final-image `16583970466`；ZIP SHA256 分别为 `d1ddce9cc89943bcd1dbeb0aa950fce0e18c3330947744f8c5729f5d2db0f4c8`、`ab0a8893fcc531f74bf47d721ee11e1d7cf698563d2b0fa53d5b15866215ea18`、`a083fb11282706903f9f4bcb27726cfaa529f991a2dd6b3af6e077b9c07c68a0`、`10fb1ba588b7a3be46928ad69d9e9df61768d473d3f31e8b452989594a73d7f5`。R578 复算 `ERROR_COUNT=0`，JDBC 39 组、S3 40 组行多重集比较 `0` mismatch，final image ID `sha256:be910e5277e105ae4abc3dedf2ecb05ffd223893436a2aa009cf652e98de6fca`。该基线保留为相邻历史证据，结论不能迁移给 Run120 或后续文档提交。

## 上一内容闭合基线（R577，Run118，2026-12-12）

`9f4465cdfe01342e0694389532d3fdfd59be2d2f` / Run118 [`48891914328`](https://github.com/enjay-s/XDuckDB/actions/runs/48891914328) 已完成五个 Job 全绿和四件 Artifact 严格语义闭合：reference `16578646181`、main/test `16581796297`、native-compose `16579358687`、final-image `16579613290`；ZIP SHA256 分别为 `d230209e80847169c2a1860a7f0d938eaa186d0f73d50f5dab44ba50e9e25ff7`、`ca9901b24d9525c203412e2932544f7c49b9a94e070c346bd1b1b543902b4ab5`、`61987f9cdf338040b9df19bdfd806da3ced996cb6e2df8d049641b3072eb5882`、`ab762ae547f32076a685feba213bbb47e6b2dc9139f863236e4922183745c528`。R577 复算 `ERROR_COUNT=0`，JDBC 39 组、S3 40 组行多重集比较 `0` mismatch，final image ID `sha256:4117975004636de343b00f77d6f22c9f184b24c45aeea6c5d2f4b0dea5847541`。该基线保留为相邻历史证据，结论不能迁移给 Run119 或后续文档提交。

## 上一内容闭合基线（R576，Run117，2026-12-12）

`1f08aab445be63a7466bca9a0bf8ae8494d9ed58` / Run117 [`48885980447`](https://github.com/enjay-s/XDuckDB/actions/runs/48885980447) 已完成五个 Job 全绿和四件 Artifact 严格语义闭合：reference `16574266944`、main/test `16578180063`、native-compose `16575214636`、final-image `16573999788`；ZIP SHA256 分别为 `4561bf62d13b291e7a0b5d409ac70ac3c0c78c6288ba61d4be71f7d149db6d43`、`96381c5fb7997e5fbf93a741ffffe79469bae993fa3246991629702360290bed`、`af0e149b27591036822045e6bef3721afc7ca9bf78567dc8dd73256635e722b7`、`fd23299eff6cf1cdc7bdc6d50a2d1b5e850de825842f5c1c1d0f7057b7a9c289`。R576 复算 `ERROR_COUNT=0`，JDBC 39 组、S3 40 组行多重集比较 `0` mismatch，final image ID `sha256:0350d65efb95bea477d639ada57c0519eb182c7c4157d3af8af5e214d53e7f02`。该基线保留为相邻历史证据，结论不能迁移给 Run118 或后续文档提交。

## 上一内容闭合基线（R575，Run116，2026-12-12）

`0703bd72327bf4c03520b02f7f99fb64fe78046d` / Run116 [`48880278835`](https://github.com/enjay-s/XDuckDB/actions/runs/48880278835) 已完成五个 Job 全绿和四件 Artifact 严格语义闭合：reference `16572341107`、main/test `16572892627`、native-compose `16573586282`、final-image `16571609878`；JDBC 39 组、S3 40 组行多重集比较 `0` mismatch，R575 复算 `ERROR_COUNT=0`。该基线保留为相邻历史证据，结论不能迁移给 Run117 或后续文档提交。

## 上一内容闭合基线（R574，Run114，2026-12-12）

`ebf644a46ba1f3ad9210dd843b84959e9ec5a076` / Run114 [`48872444356`](https://github.com/enjay-s/XDuckDB/actions/runs/48872444356) 曾完成五个 Job 全绿和四件 Artifact 严格语义闭合：reference `16568610375`、main/test `16571725445`、native-compose `16570270441`、final-image `16568274347`；JDBC 39 组、S3 40 组行多重集比较 `0` mismatch，R574 复算 `ERROR_COUNT=0`。该基线保留为相邻历史证据，结论不能迁移给 Run116 或后续文档提交。

## 上一内容闭合基线（R566，Run110，2026-12-12）

`193f8b18f910e49c582a1a26fef6286721596859` / Run110 [`48857052828`](https://github.com/enjay-s/XDuckDB/actions/runs/48857052828) 曾完成五个 Job 全绿和四件 Artifact 严格语义闭合：reference `16562175165`、main/test `16563781478`、native-compose `16562649879`、final-image `16561978325`；JDBC 39 组、S3 40 组行多重集比较 `0` mismatch，R566 复算 `ERROR_COUNT=0`。该基线保留为相邻历史证据，结论不能迁移给 Run114 或后续脱敏候选。

## 前一内容闭合基线（R564，Run109，2026-12-12）

`4386c5da7734355ac251404078d480eec9620462` 标题为 `Document Run108 artifact closeout`。Run109 [`48849043155`](https://github.com/enjay-s/XDuckDB/actions/runs/48849043155) 已终态 `completed / success`，五个 Job 全部成功；四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、`unzip -t` 和 R564 严格语义复算，`ERROR_COUNT=0`。reference QueryId `20261211_183714_00005_npswk`，final-image ID `16558788370`、reference ID `16557424281`、main/test ID `16560555830`、native-compose ID `16559218764`。该基线保留为相邻历史证据，结论不能迁移给 Run110 或后续提交。

## 前一内容闭合基线（R562，Run108，2026-12-12）

`c4c7259a5b3ad921f0f84645d2b5f262e43f2618` 标题为 `Document Run107 artifact closeout`。Run108 [`48842484397`](https://github.com/enjay-s/XDuckDB/actions/runs/48842484397) 已终态 `completed / success`，五个 Job 全部成功；四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、`unzip -t` 和 R562 严格语义复算，`ERROR_COUNT=0`。reference QueryId `20261211_180129_00007_u6nta`，main/test ID `16556318054`、native-compose ID `16556066859`、final-image ID `16555762717`。该基线保留为相邻历史证据，结论不能迁移给 Run109 或后续提交。

## 前一内容闭合基线（R557/R558，Run107，2026-12-12）

`49bccbdf404b9fde41130418bd07fc73cbfba691` 标题为 `Document Run106 artifact closeout`。Run107 [`48833612569`](https://github.com/enjay-s/XDuckDB/actions/runs/48833612569) 已终态 `Success`，五个 Job 全部成功；reference、native-compose、main/test 与 final-image supply-chain 四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、`unzip -t` 和 R557 严格语义复算。该基线的完整 Artifact 表和 QueryId 保留在 Git 历史及根工作区 R557/R558 证据中，结论不能迁移给 Run108 或后续提交。

## 前一内容闭合基线（R546/R547，Run106，2026-12-12）

`58b63f9f9e403b794917cfd8569ababd7f43cb8c` 标题为 `Document Run105 public closeout`。Run106 [`48823923093`](https://github.com/enjay-s/XDuckDB/actions/runs/48823923093) 已终态 `Success`，五个 Job 全部成功；reference、native-compose、main/test 与 final-image supply-chain 四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、`unzip -t` 和 R547 严格语义复算。该基线的完整 Artifact 表和 QueryId 保留在 Git 历史及根工作区 R547 证据中，结论不能迁移给 Run107 或后续提交。

## 前一内容闭合基线（R536/R543，Run105，2026-12-12）

`38379af4d5b29b9561dfc984adad1bd8b744d87e` 标题为 `Document Run104 CI and artifact closeout`。Run105 [`48809253315`](https://github.com/enjay-s/XDuckDB/actions/runs/48809253315) 已终态 `Success`，五个 Job 全部成功；reference、native-compose、main/test 与 final-image supply-chain 四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、`unzip -t` 和包内语义复算。该基线的完整 Artifact 表和 QueryId 保留在 Git 历史及根工作区 R536/R543 证据中，结论不能迁移给 Run106 或后续提交。

## 前一内容闭合基线（R536，Run104，2026-12-11）

`bad5a143bc2c2b9392263432b1af588d41746a22` 标题为 `Harden Grype gate malformed match handling`，加固 final image Grype 门禁对畸形 match 的处理，并包含 Run103 已引入的 Critical/High 阻断。Run104 [`48801911834`](https://github.com/enjay-s/XDuckDB/actions/runs/48801911834) 已终态 `Success`，五个 Job 全部成功；reference、native-compose、main/test 与 final-image supply-chain 四件 Artifact 均通过精确 Artifact ID 下载、ZIP SHA256、`unzip -t` 和包内语义复算。

| Run104 Artifact | ID / 来源 | ZIP SHA256 | 内容闭合 |
|---|---:|---|---|
| `trino-484-xduckdb-final-image-supply-chain` | `16534058730` | `73e3ff35fc011939e6be01d3b37cc3d853a31a920d5f617e7b81179978cb17d4` | `worker_source_commit=bad5a14`、`worker_source_dirty=false`，image ID `sha256:a785dfcd76f6144bee5e4ae174718a6610e2b31be49a5a45186a56d6740ea9ca`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2` |
| `trino-484-iceberg-reference` | `16529978040` | `72f1a74620f882132b5789431a88d16447637e09cff6b7f1ff048e1c88373b66` | QueryId `20261211_142513_00005_8guj9`，行集一致 |
| `trino-484-xduckdb-native-compose` | `16534757374` | `f9351bf84f0b6cc03a1638c1f33f162eb3333a4171008217bf40a49209e1e50d` | TPC-H SF1 `22/22 PASS`，8 张表 snapshot 匹配，72 个任务全部 `FINISHED` |
| `trino-484-xduckdb-iceberg` | `16534634909` | `828ad8d82bd2ed79ad006457b6be3882a3b66b52f4c8a06c6773352b64c3e49a` | tiny 与 REST/S3 SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，79 组差分 `0` mismatch |

Run104 状态为 `PASS_LIMITED_SCOPE_RUN104_PUBLIC_CI_FOUR_ARTIFACT_AND_GRYPE_GATE`，证据入口为 `test/detail/duckworker/2026-12-11-r534-run104-live-closeout/summary.md`。Run102 / `90bc5ab` 保留为更早内容闭合基线，其结论不能迁移给 Run104 或 Run105。

## 前一内容闭合基线（R495，2026-12-11）

`2c8b9f01573c4e53eafcedae937cd9ab22994c69` / Run98 [`48739420430`](https://github.com/enjay-s/XDuckDB/actions/runs/48739420430) 已由 R488、R490 与 R495 闭合三件 Artifact：reference ID `16498436104`、ZIP SHA256 `9a83bdedd9a214ee4b4c2933bc14f7d6fc1054c57ea799d0c9f19f4190fa6513`；native-compose ID `16499581174`、ZIP SHA256 `7c23caf077d681e2797e1317f1d84ed9a94fdaf0569da95c1b2a428cef4725ea`；main/test ID `16500770924`、ZIP SHA256 `72d77d0ec2d919824419162d6a926932c420292f0057712b405c517c99d2087e`。该基线保持为历史相邻证据，Run99 的精确结论不能迁移给后续新提交。

Run98 证据入口为 `test/detail/duckworker/2026-12-11-r495-run98-main-artifact-closeout/summary.md`、`test/detail/duckworker/2026-12-11-r495-run98-main-artifact-content/summary.md`、`test/detail/duckworker/2026-12-11-r490-run98-native-artifact-closeout/summary.md` 与 `test/detail/duckworker/2026-12-11-r488-run98-live-refresh/summary.md`。R489 在同一 clean `2c8b9f0` 上复跑本地 Gate，Python unittest `39 tests OK`、CTest `5/5 PASS`，文档、注释、header、token、workflow、supply-chain 与 diff-check 均 PASS。

## 前一内容闭合基线（R486，2026-12-11）

`792c5485502a4950e862beb80b32b8158f7ba7e4` / Run97 [`48733549424`](https://github.com/enjay-s/XDuckDB/actions/runs/48733549424) 已由 R470/R479/R486 闭合三件 Artifact：reference ID `16495901898`、ZIP SHA256 `5036eaa06a683597b5d7166d8f9a4b7e80f4cc8f08d2f9d9831bf18bab86e5bc`；native-compose ID `16497701259`、ZIP SHA256 `a9465f166804de2e2cb31eb55269b221c31ed536666e7170d1fb68abb4bc9aef`；main/test ID `16497684769`、ZIP SHA256 `ce61f996c5d7f2ba14f41e9d1f9ba2b0b420916360e04c6107e671c58b77c0eb`。该基线保持为历史相邻证据，Run98 的精确结论不能迁移给后续新提交。

## 前一内容闭合基线（R466，2026-12-11）

`6ef1b8c49d48deaefed8c7429e6479441e00df6a` / Run96 [`48728159071`](https://github.com/enjay-s/XDuckDB/actions/runs/48728159071) 已由 R466 闭合三件 Artifact：reference ID `16493226493`、ZIP SHA256 `a9e02dd332fe2f7f1d14f062fbc44a83e4a86c1d7f713fd12ca5578ffe7ccfa1`；native-compose ID `16495115612`、ZIP SHA256 `36d7f1085ac9af4a040e9cb7774b6d8b044b6790dcf34db8ecb1d537d286aa52`；main/test ID `16495446697`、ZIP SHA256 `6ca898c2fb934888cfcdf1ae5215b1fc50be95439d92b9e10748735d0b967bdb`。该基线保持为历史相邻证据，Run97 的精确结论不能迁移给后续新提交。

## 前一失败状态（R423 校订，2026-12-11）

当前远端和本地代码身份均为 [`1375273622d611b8ed2de9160b954f4ac74a1b14`](https://github.com/enjay-s/XDuckDB/commit/1375273622d611b8ed2de9160b954f4ac74a1b14)，`HEAD == origin/main == refs/heads/main`。R408 中未提交的 source / workflow / tests / docs 候选已经由 `9a4fa20`、`caa0e03` 和 `48b21a7` 收口并推送；`1375273` 是后续 docs-only 提交。

R418 复查确认 `1375273` 相对 Run91 绑定的 `48b21a7cd6aadb7e4bad211a467ed9092b722736` 只修改 `docs/compatibility.md`、`docs/release-readiness.md` 和 `docs/supply-chain.md`；`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`.github/workflows`、`tests`、`README.md`、`CONTRIBUTING.md`、`THIRD_PARTY_NOTICES.md`、`docs/capability-matrix.md` 和 `docs/comment-contracts.md` 的选择性 diff 退出码为 0。Run92 [`48710185085`](https://github.com/enjay-s/XDuckDB/actions/runs/48710185085) 已绑定 `1375273`，R421 读回 `supply-chain` job `149731222884` 已 `failed`，`java-reference` job `149731222478` 已 `completed successfully`；R422 读回 `native-compose` job `149731222920` 已成功并闭合 `trino-484-xduckdb-native-compose` Artifact ID `16486203433`，ZIP SHA256 `df73afcc08c02cb2ada3b4fa89540800cf3ad4bc0000b28fb1d22226c4955474`，TPC-H SF1 `22/22 PASS`，递归状态 `FINISHED=755`，8 张表 snapshot readback 匹配；R423 继续读回 `test` job `149731222929` 仍 `currently running`，`trino-484-xduckdb-iceberg` 主链路 Artifact 仍未出现。Run 顶层仍 `In progress`，但已不可能作为全绿 CI。R419 已闭合 Run92 reference Artifact `trino-484-iceberg-reference`：ID `16484339683`，ZIP SHA256 `62151ddfab210254ebb01dc812cddcd507555e18bbb58f52109c23babdba3bf8`，`unzip -t` PASS；`result.json` 中 Trino `484`、QueryId `20261211_040312_00005_79g29`，`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。因此 Run91 / `48b21a7` 仍是最近完整闭合的公开 CI / 三件 Artifact 内容证据，不能写成当前 `1375273` 已闭合。

最近完整闭合的公开 CI 是 Run91 [`48705379475`](https://github.com/enjay-s/XDuckDB/actions/runs/48705379475)，标题 `Refresh DuckWorker evidence boundaries`，触发时间 `2026-12-11T03:23:06Z`。公开页面已为 `Success`，`supply-chain`、`java-reference`、`native-compose` 与 `test` 四个 Job 均成功。R410 已闭合 reference Artifact `trino-484-iceberg-reference`，ID `16483781161`，ZIP SHA256 `d0c86758ce10bded6f0d6cb73c11b6346d332619c6a5d3261cddc5c589e3a270` 与页面 digest 一致，`unzip -t` PASS；`result.json` 中 Trino `484`、QueryId `20261211_032418_00005_ikc8d`，`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R414 已闭合 native-compose Artifact `trino-484-xduckdb-native-compose`，ID `16485100413`，ZIP SHA256 `9ad0c719e9d6ddb505699aca1b125ff4a992b2deb0370ffd72b42a9a823803c5` 与页面 digest 一致，`unzip -t` PASS；包内 TPC-H SF1 q01–q22 `22/22 PASS`、native demo `6/6` Task `FINISHED`、8 张表 snapshot readback 全匹配。R415 已闭合 main/test Artifact `trino-484-xduckdb-iceberg`，ID `16483579558`，ZIP SHA256 `c5ef99effceeb96cfb1d57cfbfe9b8a365fffa02d4c97bb45298248f65710f34` 与页面 digest 一致，`unzip -t` PASS；包内 `worker_source_commit=48b21a7...`、`worker_source_dirty=false`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory、post-load、JDBC / S3 Iceberg 差分均有证据。

因此 Run91 / `48b21a7` 的公开 CI / 三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`，不再依赖 Run90 / `796dbda...` 的历史闭合基线；当前远端 HEAD `1375273` 的 reference 与 native-compose Artifact 已分别通过，但整 Run 已因 supply-chain 失败改判 `FAIL/PARTIAL`，main/test Artifact 内容层仍 `NOT_RUN`。失败直接原因是 docs contract audit 在 GitHub 独立 checkout 中把 Codex 工作区外证据链接判为断链；R422 已把仓外证据从 Markdown 链接改为 Codex 根工作区路径文本，并由文档 Gate 拒绝逃出仓库的相对链接；该修复候选的精确 SHA 与新 Run 以提交推送后的读回为准，不能迁移给 Run92。无 `ORDER BY` 的 Iceberg 查询存在合法并列顺序，差分按行多重集和候选集合判定，不要求 Java 与 Native 选择同一顺序。最终镜像 SBOM/Grype、跨物理主机、生产 Catalog/HDFS/真实业务数据、长稳与泄漏、等资源性能、canary、灰度、滚动升级和自动回滚仍未闭合，企业级整体保持 `PARTIAL`。`test/detail/duckworker/2026-12-11-r409-current-head-48b21a7-run91-verified-wait/summary.md`（R409 证据入口为 current head Run91 verified wait，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r410-run91-reference-artifact-content/summary.md`（R410 证据入口为 Run91 reference Artifact content closeout，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r411-run91-step-level-verified-wait/summary.md`（R411 证据入口为 Run91 step-level verified wait，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r413-run91-takeover/summary.md`（R413 证据入口为 Run91 takeover verified wait，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r414-run91-native-artifact-content/summary.md`（R414 证据入口为 Run91 native Artifact content closeout，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r415-run91-main-artifact-content/summary.md`（R415 证据入口为 Run91 main/test Artifact content closeout，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r417-local-doc-head-identity-drift/summary.md`（R417 证据入口为 local docs-only HEAD identity drift，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r418-remote-1375273-run92-readback/summary.md`（R418 证据入口为 remote 1375273 / Run92 readback，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r419-run92-reference-artifact-content/summary.md`（R419 证据入口为 Run92 reference Artifact content，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r420-run92-verified-wait-no-new-artifacts/summary.md`（R420 证据入口为 Run92 verified wait，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r421-run92-supply-chain-failed-runtime-still-running/summary.md`（R421 证据入口为 Run92 supply-chain failed，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r422-run92-native-artifact-after-supply-failure/summary.md`（R422 证据入口为 Run92 native Artifact，Codex 根工作区证据），`test/detail/duckworker/2026-12-11-r423-run92-test-still-running-no-main-artifact/summary.md`（R423 证据入口为 Run92 test still running / no main Artifact，Codex 根工作区证据）。

## 历史权威状态（R381，2026-12-11）

R381 时点的远端代码身份是 [`5c18e2002e1528ffc94bcb33893354131bf3ad42`](https://github.com/enjay-s/XDuckDB/commit/5c18e2002e1528ffc94bcb33893354131bf3ad42)。R365 读回本地 `HEAD` 与本地 `origin/main` 均为该 SHA。该提交标题为 `Document Run87 artifact closeout`，主要用于记录 Run87 artifact closeout；R377 公开 HTML 快照显示 Run88 [`48679564595`](https://github.com/enjay-s/XDuckDB/actions/runs/48679564595) 已为 `Success`，Artifact 区包含 reference、native-compose 与 main/test 三件。main/test `trino-484-xduckdb-iceberg` Artifact ID `16472806940`，页面 digest / ZIP SHA256 `37847acf7ac96026d26e9bde480574e3e352f65da3a6eebadb280f24032bf8fe`，`unzip -t` PASS；包内 `worker_source_commit=5c18e2002e1528ffc94bcb33893354131bf3ad42`、`worker_source_dirty=false`、Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`。

上一闭合基线 `5fea76e8d37a4fb4e38968c82908790043399671` 触发 Run87 [`48654970227`](https://github.com/enjay-s/XDuckDB/actions/runs/48654970227)，R363 已在 2026-12-11 06:24 CST 读到公开 Run 终态 `Success`，四个 Job `supply-chain`、`java-reference`、`test`、`native-compose` 均成功。`test` 步骤 1–14 和 16 成功，步骤 15 `收集 SF1 成员就绪诊断` 按成功路径跳过；步骤 14 `REST/S3 上的 TPC-H SF1` 于 `2026-12-10T22:16:31Z` 至 `22:21:59Z` 完成，主 Artifact 于 `22:22:00Z` 上传。

R363 已通过数字 Artifact ID 下载并复算三件 ZIP：reference `16460450711`、main `16461348987`、native-compose `16462182032`。三个 ZIP SHA256 分别为 `078193e74a0907a4a5107bd8cc4f10bb2ce06e6ebb606e65725e935f32d70241`、`cd0511482adc6510c4b55d2e98c7b0516eb2470f56abec03b8fa4fde62269766`、`d8faddd13bb5a3e8433bbbcbf6903c205d8aaf59c2cb2416f0ad18ee970ec15b`，均与 Run 页面 digest 匹配且 `unzip -t` 通过。主 Artifact 的 tiny/SF1 identity 均明确记录 `worker_source_commit=5fea76e...`、`worker_source_dirty=false`、Trino `e2d50bb...`。

包内复算结果为 reference QueryId `20261210_214652_00005_cz6r8` 行集一致，Native Compose `22/22 PASS`，tiny TPC-H `22/22 PASS` 且 221 个 DuckWorker Task 全 `FINISHED`（Native 与 Java 对照 Task 合计 442 个），REST/S3 SF1 TPC-H `22/22 PASS` 且 240 个 DuckWorker Task 全 `FINISHED`（Native 与 Java 对照 Task 合计 480 个），四并发 8 批 `32/32 PASS`。JDBC 与 S3 两类 Iceberg 差分均通过 8 个主查询、2 个窗口、3 个 LIMIT 合同、4 组 UNION/聚合、6 组集合运算、Boolean、位置删除、schema evolution、identity partition 和四类只读拒绝；S3 路径另验证 TLS 负向和 Worker 掉线后新查询恢复。无 `ORDER BY` 的并列 `LIMIT` 按候选集合合同判定。

因此 `5c18e200` / Run88 在 GitHub Actions 单宿主机、公开 Trino 484/Iceberg fixture、双 Worker Compose 拓扑中的精确 CI 与三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`。R378 复核 final image SBOM/Grype 环境：Docker daemon 仍不可用；隔离 `dockerd` 在临时 data-root/exec-root/socket 与空配置下失败为 `dockerd needs to be started with root privileges`；替代构建/镜像工具不可用。R379 进一步确认当前工作树有 `src/plan/fragment.hpp` 与 `src/task/split_queue.hpp` 的非本轮源码 dirty，当前 diff 仅为中文注释改写，但仍不能作为干净 `5c18e200` final image 构建输入。R380 已把 final image owner 固化为外部执行合同。R381 继续把 Dockerfile build 输入精确化为 `CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`、`Dockerfile` 和 `.dockerignore`，其中只有上述两个 `src/` 文件 dirty，非 `src` 镜像输入未观察到 dirty；同时确认远端 `refs/heads/main` 未漂移，Docker buildx 插件虽存在但默认 builder 因 daemon 不可用而为 `error`。R382 审计发布治理：仓内已有 CODEOWNERS、模板和 CI 合同，但 GitHub 平台 branch protection / rulesets 因 API rate limit 未验证，发布治理为 `PARTIAL_WITH_PLATFORM_UNVERIFIED`。后续必须在受控 Docker/rootless builder 环境中以干净候选 SHA 构建最终镜像，保存 image identity、SBOM、Grype JSON、工具/DB 版本、checksum、漏洞分诊和同一镜像运行回读。历史 localrun 中 Syft/Grype 可用于 R377 Artifact payload 补强扫描，三件 payload packages/matches 均为 `0`，但这不是最终镜像扫描。因此最终镜像供应链扫描仍为 `BLOCKED_ENV/NOT_RUN`。这些闭合不覆盖最终 Docker image、跨物理主机、生产 Catalog/HDFS/真实数据、长稳泄漏、等资源性能、灰度回滚和安全治理，企业级整体仍为 `PARTIAL`。

上一文档提交 `b69d2d2` 的 Run86 已由 R354 完成终态和三件 Artifact 内容闭合：四个 Job 均 success，reference/main/native-compose ZIP SHA256 分别为 `564ae07ad1da83a6a819d55ae3661840bbc35e49fba78fab25282aa74b23381a`、`a3c62502cfcc23f259268d7a216bd59cff9c024078dbb5eb85c90ff0bb8ac4d3`、`85a542e911bb583e6ed5dbf733d642feb60bd9d15ed11d29d25b34b36df1c1a3`。该事实证明上一文档 SHA 的公开 CI 与 Artifact 层已闭合，但不能替代 `5fea76e` 的 Run87 精确终态。

R381 时点最新远端 HEAD 是 `5c18e200`，当时最新精确整 Run 闭合基线是 Run88 [`48679564595`](https://github.com/enjay-s/XDuckDB/actions/runs/48679564595) / `5c18e200`。R377 复核 reference Artifact：ID `16471033769`，ZIP SHA256 `94bb5d01ffdf4cb56c0f511ae764ceca42b6ccbc45873dc85addfc787a755e01`，`unzip -t` PASS，QueryId `20261211_001410_00005_hpm9y` 行集一致；native-compose Artifact：ID `16472481340`，ZIP SHA256 `c20f0f2520c096dcccfc9418b8e98bd6ea81a4d03957f8bcedb299c3068ba968`，TPC-H `22/22 PASS`，写拒绝与 snapshot 合同通过；main/test Artifact：ID `16472806940`，ZIP SHA256 `37847acf7ac96026d26e9bde480574e3e352f65da3a6eebadb280f24032bf8fe`，tiny/SF1/并发与 JDBC/S3 Iceberg 合同通过。Run87 [`48654970227`](https://github.com/enjay-s/XDuckDB/actions/runs/48654970227) / `5fea76e` 与 Run83 [`48636879043`](https://github.com/enjay-s/XDuckDB/actions/runs/48636879043) / `93faf62` 保留为历史完整基线。

| Artifact | ID | ZIP SHA256 | 闭合结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16460450711` | `078193e74a0907a4a5107bd8cc4f10bb2ce06e6ebb606e65725e935f32d70241` | QueryId `20261210_214652_00005_cz6r8` 行集一致 |
| `trino-484-xduckdb-iceberg` | `16461348987` | `cd0511482adc6510c4b55d2e98c7b0516eb2470f56abec03b8fa4fde62269766` | `unzip -t` PASS；包内源码身份为 `5fea76e`、`worker_source_dirty=false` |
| `trino-484-xduckdb-native-compose` | `16462182032` | `d8faddd13bb5a3e8433bbbcbf6903c205d8aaf59c2cb2416f0ad18ee970ec15b` | TPC-H `22/22 PASS`，关键 6 Task `FINISHED` |

主链路 Artifact 的精确内容为 tiny TPC-H `22/22 PASS`、221 个 DuckWorker Task 全 `FINISHED`，REST/S3 SF1 TPC-H `22/22 PASS`、240 个 DuckWorker Task 全 `FINISHED`，四并发 8 批 `32/32 PASS`。442/480 是同一批记录中 Native 与 Java 对照 Task 的合计数，不能作为 DuckWorker 单端 Task 数。负载后 Q06、query-memory、8 表快照回读、JDBC/S3 各 8 个主差分查询、窗口、LIMIT、`UNION ALL`、集合运算、Boolean、位置删除、schema/identity partition、TLS 负向、写拒绝和 Worker 掉线恢复均通过。

该证据绑定 GitHub Actions 托管单宿主机、公开 TPC-H/Iceberg fixture 和双 Worker Compose。它闭合 `5fea76e` 的公开 CI 与 Artifact 层，但不把生产平替升级为 `VERIFIED`。R363 正式证据入口为 `test/detail/duckworker/2026-12-11-r363-run87-main-artifact-closeout/`。R322 对 source/build context 做 Syft/Grype 补强扫描，Syft artifacts `87`、Grype matches `0`，但这不是 final Docker image scan。最终镜像 SBOM/Grype、跨物理主机、生产 Catalog/HDFS/真实业务数据、长稳与泄漏、等资源性能、canary、灰度、滚动升级和自动回滚仍未闭合。

## 验证基线与历史 Run

Run87/`5fea76e` 是历史权威 CI 基线之一，当前权威身份以文首 Run91 / `48b21a7` 为准。Run83/`93faf62`、Run76/[`4fdf909`](https://github.com/enjay-s/XDuckDB/commit/4fdf909cfbeb292f64536d030976b99df498be18) 的 [Run 48609912459](https://github.com/enjay-s/XDuckDB/actions/runs/48609912459) 是较早的完整 Artifact 基线，三个 Artifact digest、包内源码身份和 R280 行集语义均已闭合。Run77 至 Run82 的结果分别绑定 `1e1b47d`、`ec4ca6a`、`b7302c1`、`9edfa53`、`12a5d60` 和 `3243074`，只能作为历史审计，不能迁移到 `5fea76e`。

R311 至 R319 记录了 Run83 从运行中到 reference、native-compose 先后可见的过程。R320 已取得整 Run `Success` 和主链路 Artifact，因此过程中的 HTTP `404` 或 `PARTIAL/RUNNING` 只代表当时观测，不再是当前状态。完整轮询流水和不可变证据保存在工作区 R311 至 R320 的 `test/detail/duckworker/` 目录。

| Artifact | ID | Size | SHA256 digest |
|---|---:|---:|---|
| `trino-484-xduckdb-iceberg` | `16437519586` | `568683` | `sha256:16a732ecf8c99c89b83859484f5f1916c793a5628a20b437d457ab647c1e485b` |
| `trino-484-xduckdb-native-compose` | `16436054540` | `257170` | `sha256:2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d` |
| `trino-484-iceberg-reference` | `16434463561` | `78538` | `sha256:42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55` |

Run76 full artifact 覆盖 tiny TPC-H `22/22 PASS`、REST/S3 SF1 TPC-H `22/22 PASS`、SF1 并发 `32/32 PASS`、`query-memory=PASS`、post-load q06 `PASS`、JDBC/S3 Iceberg 差分、只读写入拒绝、TLS 负向和 Worker-loss 恢复。R280 行集复核显示两组各 `20/20` 主查询叶节点行多重集通过，其中 9 个同时顺序一致，11 个仅顺序不同；窗口查询 `2/2` 顺序一致。无 `ORDER BY` 的 `LIMIT` 用例只要求 Native 返回行属于 eligible 行集合，不要求 Java 与 Native 选择同一组合法并列行。native-compose artifact 同样记录 TPC-H `22/22 PASS` 和双 Worker 退出码 `0`，Java reference artifact 记录 `actual == expected`。

R300 新增的 Run80 native-compose 证据身份如下。它只覆盖双 Worker Compose 的 TPC-H、写入拒绝、Task 状态、运行时指纹和快照回读，不替代 Run80 `test` Job 的完整主链路矩阵。

| Run / Commit | Native Artifact | ID | ZIP SHA256 | 内容结果 |
|---|---|---:|---|---|
| Run80 / `9edfa53` | `trino-484-xduckdb-native-compose` | `16449435124` | `d00aee843cdf3c8778c3e9f119b738c73e555018965d2dafca88bfb9ea38f288` | TPC-H `22/22 PASS`；QueryId `20261210_193719_00012_cee7r`，6/6 Task `FINISHED`；写拒绝 QueryId `20261210_193728_00031_cee7r` 为 `PERMISSION_DENIED`；8 表快照一致 |

R301 闭合的 Run79/`b7302c1` 三件 Artifact 如下。它是历史完整 Artifact 身份，不能替代当前 `93faf62` / Run83 的精确 SHA 证据。

| Artifact | ID | ZIP SHA256 | 内容结果 |
|---|---:|---|---|
| `trino-484-iceberg-reference` | `16445051864` | `c412d8bcdfc60e6d99710fe8e770450dd665765c3c785618a5f093ed1e4763dd` | Java reference 查询与预期行集一致 |
| `trino-484-xduckdb-iceberg` | `16447781711` | `3ac5f76bfb358dc58b1a91efb9fb736e321251ba3bca9078f8fcd9fbc40aa6c3` | tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，post-load `PASS`，JDBC/S3 差分 mismatch `0` |
| `trino-484-xduckdb-native-compose` | `16447340513` | `ddf98be7e454f9057917d2cd16feb7f287f2722b68dd15dc951e75ad85ac9120` | TPC-H `22/22 PASS`，6/6 Task `FINISHED`，写拒绝和快照回读通过 |

Run81/`12a5d60` 的 reference Artifact `dea03fdcbfdfee56edaade7146c270cd4b2182538a0ec4442e2cf27fd21e63df` 已闭合 digest/content。R310 下载并校验其 native-compose Artifact `16451044818`，ZIP SHA256 `1c6bd0cbf5c26efc45f713f717aff8b2c45249db09da10bed2623e481c7264bd`，`unzip -t` 通过，包内 TPC-H `22/22 PASS`，双 Worker 的 6 个关键 Task 均为 `FINISHED`，写拒绝为 `PERMISSION_DENIED`，8 表快照回读一致。该结果只绑定 Run81 的 native-compose 层，不能迁移到 Run83 / `93faf62`。

Run83/`93faf62` 的 reference Artifact `424638d1a94c573038f1212db1538803ba3c085f1c21e25165ca65410953c90b` 已闭合 digest/content；包内 QueryId `20261210_201203_00005_vgavu`，`actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R318 已进一步下载并校验 Run83 native-compose Artifact `16453751508`，ZIP SHA256 `8d45ea2261e95b155a921584a39f51b63ba644f111d4035d69a5a75c6104136a` 与页面 digest 一致，`unzip -t` 通过，包内 TPC-H SF1 `22/22 PASS`，关键 Native QueryId `20261210_202947_00012_gqjqf` 的 6 个 Task 均 `FINISHED`，写拒绝为 `PERMISSION_DENIED`，8 表快照回读一致，双 Worker 指纹一致且退出码均为 `0`。R320 已在 04:39 CST 读到 `test` Job 成功和主链路 Artifact `16454037636`，04:45 CST 读到整 Run `Success`。主链路 ZIP SHA256 `d26e20c7afae06344a4e2d2f985be40a2fc9a345115673637c137102c853f0a0` 与页面 digest 一致，包内 `worker_source_commit=93faf623348f821b4d1dfdf011c3d2a5707ed86c`、`worker_source_dirty=false`；tiny/SF1 各 `22/22 PASS`，Task 分别为 221/240 个 `FINISHED`，并发 `32/32 PASS`、350 个 Task `FINISHED`。Run83 的精确公开 CI 和三件 Artifact 层因此为 `VERIFIED`，生产准出仍为 `PARTIAL`。

Run80 包内双 Worker image ID 均为 `sha256:b38fd947e422ab99ba7564cfc4bc8442d4bbe4ee78663bb9b2e2e2c45a82feb4`，Worker SHA256 均为 `d4b35d3f7ee5f2c7005a3d3010b27a6c5d3d52b4a49fdb0d206e95bceb4f3eb1`，DuckDB library SHA256 均为 `3a85c89bb05686a75dec4faae3aa7f818fabb3751be831e72ccbe1aca8806b1b`。R321 再次确认当前 shell 中 `docker version --format '{{json .}}'` exit `1`，Docker client `20.10.24` 但 `Server=null`，daemon 不可连接；`syft` 与 `grype` 均为 `NOT_FOUND`，最终镜像 SBOM/Grype 仍为 `BLOCKED_ENV/NOT_RUN`。

主 CI 与 Native Compose 记录的二进制 SHA256 不同，原因是构建目标和路径不同：GitHub `test` job 配置 `build/release` 并构建整棵树，Dockerfile 配置 `build`、`BUILD_TESTING=OFF` 并只构建 `xduckdb-local-worker`。两者都绑定 `4fdf909` 且 `worker_source_dirty=false`，各自双 Worker 指纹一致；release 准出仍需可复现构建或最终镜像身份对齐。

Run72 [`5fdd5c6`](https://github.com/enjay-s/XDuckDB/commit/5fdd5c63e98159f4d77ad8997d82c049755bfc48) / Run [48591512812](https://github.com/enjay-s/XDuckDB/actions/runs/48591512812) 保留为更早的完整 Artifact 基线，总时长 `36m 17s`。它覆盖同类 tiny/SF1、并发、内存、差分和恢复合同，但精确结论不迁移到 Run83。历史 [XDuckDB `aeef417`](https://github.com/enjay-s/XDuckDB/commit/aeef417bfe302badf0ef6bd79ba2a3afb06ee8e7) / Run [48542341480](https://github.com/enjay-s/XDuckDB/actions/runs/48542341480) 是剩余执行合同注释历史基线；[XDuckDB `d4eba12`](https://github.com/enjay-s/XDuckDB/commit/d4eba1237a5f6445d04de005a1b29f3f20005f53) / Run [48518473784](https://github.com/enjay-s/XDuckDB/actions/runs/48518473784) 是 R64 对象所有权注释历史基线。二者仍可用于历史审计，但不能替代当前 `93faf62` 的精确 SHA 准出。

R63 [`4ed324f`](https://github.com/enjay-s/XDuckDB/commit/4ed324f10efc0195fdffabd9ea78fa3944794b35) 的 Run [48517714425](https://github.com/enjay-s/XDuckDB/actions/runs/48517714425) 也已取得相同的三 Job 全绿和 Artifact digest 匹配；R63 与 R64 均为注释和文档提交，不改变运行逻辑。R56 [`82cec68`](https://github.com/enjay-s/XDuckDB/commit/82cec68ecef6d3be9b6b829a154fc31ed6edb197) 的 Run [48502179008](https://github.com/enjay-s/XDuckDB/actions/runs/48502179008) 是包含产品代码合同扩展的历史能力基线，覆盖 TPC-H SF1 q01–q22、REST/S3 与 JDBC/Iceberg 差分、布尔列、集合运算、LIMIT、双 Worker native-compose、排空退出码、资源限额和 Java Page/结果对照。R63/R64 的公开 Artifact 重新执行了同一套核心矩阵；本地 CTest 在正确 GCC 11 运行库下为 5/5 PASS。Run76 继续固定 [Trino 484](https://github.com/trinodb/trino/releases/tag/484) 和 DuckDB `d54cbbe3df17e8e5ce68312f483b4155836112aa`。

R52 的 [XDuckDB `67f3ce6`](https://github.com/enjay-s/XDuckDB/commit/67f3ce6a95b9a6291426a5e5d4469e21d389880c) 与 Run [48464081601](https://github.com/enjay-s/XDuckDB/actions/runs/48464081601) 是更早的公开证据。该提交的三个 Job 均成功，Artifact digest 已核对，覆盖 tiny TPC-H q01–q22、REST/S3 SF1 q01–q22、SF1 四并发 32 次查询、probes、post-load q06、双 Worker native-compose 和 Java Page/结果对照。`67f3ce6` 相对 `48d0fd4` 只增加安全、贡献和治理文档，产品代码树没有差异。历史结论保留用于审计；R416 后当前能力判定以文首 Run91 / `48b21a7` 的 CI/Artifact 为准。

[XDuckDB `3f86cb4`](https://github.com/enjay-s/XDuckDB/commit/3f86cb41840714972431d337cfe68ea16746dfdc) 是计划对象所有权注释基线。其 Run [48455215239](https://github.com/enjay-s/XDuckDB/actions/runs/48455215239) 的三个 Job 均成功，三件 Artifact 的 digest 已逐项核对；R45 相对 R41 只补充计划对象和远端页所有权注释，R41 只补充计划解析文档。该身份用于解释注释合同的历史落点；当前注释合同以 `48b21a7` 及其 Run91 精确 CI 身份为准。

[XDuckDB `8655b8e`](https://github.com/enjay-s/XDuckDB/commit/8655b8eb1975cac47f0e59af9e4d43f74c5496e0) 是 Direct Exchange token gap 合同的历史验证基线。其 Run [48416431714](https://github.com/enjay-s/XDuckDB/actions/runs/48416431714) 中三个 Job 均成功，公开制品包含 TPC-H tiny 与 SF1 REST/Iceberg 对照的 q01–q22 结果，以及 q18 的 Java 与 XDuckDB `EXCEEDED_LOCAL_MEMORY_LIMIT` 错误对照。

[XDuckDB `323cd45`](https://github.com/enjay-s/XDuckDB/commit/323cd457d87ad8c13eff68b019b1b1afc4527264) 是更早的历史公开发布基线。其 GitHub Actions Run [48249572527](https://github.com/enjay-s/XDuckDB/actions/runs/48249572527) 已通过三个 Job、SF1 串行 22/22 和四并发 32/32。当前正文还包含该历史基线之后落地的窗口、集合运算、资源错误映射和 token gap 合同；评审当前能力时应以文首 `48b21a7` 的精确 Run91 CI/Artifact 为准。变更 Trino 版本或 DuckDB gitlink 时，须重新核对任务协议、Block 编解码和真实 Stage 路由。

Run83 证据闭合 `93faf62` 精确提交的公开 CI、三个 Artifact digest、核心内容断言和行集语义复核，覆盖 tiny/SF1 TPC-H 22/22、双 Worker Compose、Java reference、并发、query-memory、post-load、TLS 负向、Worker-loss 恢复和恢复查询 6 Task `FINISHED`。Run76 `4fdf909`、Run72 `5fdd5c6`、`aeef417`、R64/R63 同构身份保留为历史注释与文档基线。R56 证据继续保留为产品代码扩展历史基线，R52 及更早证据用于历史审计。后续提交若改变 `src/`、构建脚本、CI 工作流或测试代码，必须为新 SHA 重新取得精确 CI；注释和文档提交也应通过聚焦 Gate 和精确 SHA CI。跨物理主机、生产 Catalog/HDFS/真实数据、长稳与泄漏、完整故障矩阵、等资源性能、滚动升级、自动回滚、独立审批以及最终镜像漏洞 remediation 仍需目标环境验收，因此企业生产完全替换状态保持 `PARTIAL`。

| 维度 | 已验收的范围 |
|---|---|
| 拓扑 | 原版 Trino Coordinator 与两台 XDuckDB，Java Worker 单独运行作对照。Compose 使用 Linux x86-64。 |
| 表与文件 | Iceberg v2、Parquet，支持本地文件和固定 S3 前缀。以 Parquet 顶层字段 ID 和 split 范围选列及行组。 |
| 删除与演进 | 覆盖 Parquet 位置删除、顶层字段改名、新增无初始默认值的可空列，以及 BIGINT/VARCHAR identity 分区。 |
| 类型 | Iceberg 物理扫描覆盖 `INTEGER`、`BIGINT`、`VARCHAR`、`DATE`、`DECIMAL`、`BOOLEAN`。`VARBINARY` 在特定 Trino 中间状态中使用，不作为 Iceberg 物理扫描类型。 |
| 计划 | 已对账的 TPC-H 形态包括扫描、Filter/Project、广播及分区 Join、分阶段聚合、DISTINCT、有序归并、排序和 TopN。同一 SQL 在配置、Catalog 或版本变化后可能生成不同 Fragment。 |
| 交换 | Direct Exchange 通过 HTTP 或 HTTPS 按 token 读取未加密、未压缩的 Trino Page。管线输出覆盖 `PARTITIONED`、`ARBITRARY` 和 `BROADCAST`。 |
| 恢复 | `retry-policy=NONE` 时，Worker 掉线可使在途查询失败。替代 Worker 注册后，新查询可恢复。 |
| 验证层级 | 官方 Java Page 字节对照、Iceberg 差分、单机双 Worker SF1/SF10 和双 Worker Compose SF1。跨物理主机与生产长稳待验收。 |

在 [仓内 Compose 配置](../deploy/native-iceberg/config/native.properties) 中，Coordinator 自身不调度数据 Task，关闭动态过滤、交换压缩、spooling 和内部 HTTP/2。等值删除、Iceberg v3 deletion vectors、其他数据文件格式、其他 Connector 及 DDL/DML 超出当前发布合同。JSON 或请求合同错误会在 Task 创建时同步返回 `400`；已识别但当前语义未实现的 Fragment 在注册模式下登记为 `FAILED` Task，并返回 `REMOTE_TASK_ERROR` / `65542`。同一查询不会自动改派 Java Worker。

## 主要 HTTP 合同

下表使用注册模式的路径。回环回放模式把 Task 路径固定为 `/v1/task/local`，调用者和配置见[回放说明](../README.md#回放原版-taskupdate)。
请求从解码到执行的分层见[架构与执行合同](architecture.md#taskupdate-在哪里解析)。
逐路由的状态码、响应头和重试语义见 [HTTP 接口合同](api.md)。

| 方向 | 请求 | 合同 |
|---|---|---|
| Worker → Coordinator | `POST /v1/announce` | 携带内部认证，通告 Worker 地址。节点版本固定为 484。 |
| Trino → Worker | `GET /v1/info` | 读取节点身份和 `ACTIVE`、`SHUTTING_DOWN`。此路由供节点发现读取。 |
| Trino → Worker | `GET /v1/memory` | 通告 Exchange Page 池容量、实时保留字节以及 Query/Task 保留分项。DuckDB 受管内存和进程 RSS 需另从指标、DuckDB 日志或 cgroup 核对。 |
| Trino → Worker | `POST /v1/task/{taskId}` | 首包绑定 `PlanFragment`，后续包复用计划，应用 `splitAssignments`、`noMoreSplits` 和版本化 `outputIds`。成功返回 TaskInfo。 |
| Trino → Worker | `GET /v1/task/{taskId}` 和 `/status` | 分别读取 TaskInfo 和 TaskStatus。轮询可使用 `X-Trino-Current-Version`，忙时可收到此前发布的快照。 |
| 消费者 → 生产者 | `GET /v1/task/{taskId}/results/{buffer}/{token}` | `200` 携带 Page，`204` 为空。`X-Trino-Buffer-Complete` 区分仍待输出与 EOS，`X-Trino-Task-Failed` 传递失败。 |
| 消费者 → 生产者 | `GET .../results/{buffer}/{token}/acknowledge` | 确认 token 之前的页。下一次取页请求也会确认已消费的前缀。 |
| 消费者 → 生产者 | `DELETE .../results/{buffer}` | 关闭结果缓冲，成功返回 `204`。 |
| Trino → Worker | `DELETE /v1/task/{taskId}` | 取消 Task 并返回状态。 |
| 运维 → Worker | `GET /v1/xduckdb/metrics` | 使用内部认证，读取 `task_http_503` 和 `task_http_413` 的分类累计计数。 |

每个 Task 实例的结果页 token 从 0 开始。注册模式可能先收到取页再收到 TaskUpdate。Worker 可以先用稳定实例身份返回未完成空页，首包创建时沿用该身份。下游仅在消费成功后推进 token，读取 EOS 后关闭上游缓冲。HTTP 认证、路由及响应实现见 [local_worker.cpp](../src/server/local_worker.cpp) 和 [direct_exchange_client.cpp](../src/exchange/direct_exchange_client.cpp)。

## 计划类型与交换编码

一个逻辑类型能否在指定算子中使用，由该算子的输入和输出绑定决定。`scan_type()` 校验 Iceberg 物理列，`block_type()` 校验 Page 表示。DECIMAL 还保留精度和刻度，分阶段聚合以函数签名确定状态类型。[扫描列绑定](../src/plan/node/scan.cpp) · [类型映射](../src/plan/type/mapping.cpp) · [聚合状态类型](../src/plan/function/aggregate.cpp)

| Trino 逻辑类型 | Page Block | Iceberg 物理扫描 | 绑定要点 |
|---|---|---|---|
| `BIGINT` | `LONG_ARRAY` | 支持 | 用于受支持的表达式和交换输入。 |
| `INTEGER`、`DATE` | `INT_ARRAY` | 支持 | 共享物理编码，按各自逻辑类型绑定 Parquet、比较和转换。 |
| `DECIMAL(p,s)` | `p ≤ 18` 使用 `LONG_ARRAY`，其余使用 `INT128_ARRAY` | 支持 `1 ≤ p ≤ 38`、`0 ≤ s ≤ p` | 扫描和计算保留 `p` 与 `s`。`SUM`、`AVG` 的 PARTIAL 状态使用 `VARBINARY`。 |
| `VARCHAR` | `VARIABLE_WIDTH` | 支持 | 按绑定的物理列和表达式处理。 |
| `BOOLEAN` | `BIT_ARRAY` | 支持顶层 Parquet BOOLEAN | 区分 TRUE、FALSE 和 NULL。已对照物理列投影、筛选、分组、HASH 交换和 COUNT。identity 分区类型仍为 BIGINT、VARCHAR。 |
| `VARBINARY` | `VARIABLE_WIDTH` | 拒绝 | 用于指定的 Trino 中间状态，例如 DECIMAL 部分聚合。 |

## 当前计划能力

发布身份以 Git commit 及制品校验和为准。当前合同包含节点与 Query 的 Exchange 页记账、分区 Join 预取、排名窗口、普通 LIMIT、`UNION ALL` 聚合，以及 Trino 484 将 `INTERSECT ALL` 和 `EXCEPT ALL` 规划为多路 Exchange、整分区计数窗口和重数过滤的执行形态。读取结果时核对 binary 与实际载入的 DuckDB 库 SHA256、运行开关和实际 Fragment。[源码定位与回归矩阵](../CONTRIBUTING.md)

候选通过内部认证的 `GET /v1/task/{taskId}/exchange-timing` 提供终态交换计时。已登记但未到终态的 Task 返回 `409`，记录不存在时返回 `404`。[终态回读](../src/server/local_worker.cpp)

### 计划形态

Worker 根据 Trino 484 发来的 Fragment 决定是否能执行。评估新查询时，先看 `EXPLAIN (TYPE DISTRIBUTED)` 里的输入来源、分区方式、表达式和聚合阶段，再回读实际 Task 路由与结果。

| 形态 | 当前绑定条件 |
|---|---|
| 扫描、Filter、Project | 只读 Iceberg v2 `DATA` 表，匹配 Catalog、`partitionedSources` 和顶层字段 ID。扫描投影按上表物理类型绑定，过滤和输出表达式各自校验输入类型。布尔范围端点使用与常量相同的 BIT_ARRAY 类型校验。[扫描](../src/plan/node/scan.cpp) · [表达式](../src/plan/expression/parser.cpp) |
| 普通 `LIMIT` | 扫描侧可在 `PARTIAL` 处限制行数。最终远端 `LIMIT` 在单 Task 上接收无序 `GATHER`，可经过保持列序的本地 `GATHER`。`WITH TIES` 及要求预排序的 `LIMIT` 会被拒绝。[排序与 LIMIT](../src/plan/node/ordering.cpp) |
| Join | 覆盖受支持的分区 `INNER`、`LEFT`、`RIGHT`、`FULL` 和广播 `INNER`、`LEFT` 形态。键类型相同，远端输入需匹配分区方式。分区 `FULL` 已用双远端 Iceberg 输入验证，保留两侧未匹配行和重复匹配。零等值键只接受指定的广播 `INNER` 形态。外连接的匹配谓词按 `ON` 语义绑定，已验证跨输入列比较。`NOT IN` 只覆盖当前识别的广播 SemiJoin 加 `NOT` 形态。[Join](../src/plan/node/join.cpp) · [对照用例](../deploy/java-reference/verify_projection_suite.py) |
| 分阶段聚合与去重 | 支持指定的 `COUNT`、BIGINT `SUM`、DECIMAL `SUM`/`AVG`、`BOOL_OR` 及固定宽度 `MIN`/`MAX`。聚合节点校验分组、输入布局和阶段，函数绑定校验 `functionId`、参数与状态。聚合调用上的 `DISTINCT`、`FILTER`、mask 或 `ORDER BY` 会被拒绝。由分组键实现的去重走独立路径。[聚合节点](../src/plan/node/aggregation.cpp) · [聚合函数](../src/plan/function/aggregate.cpp) |
| 排名窗口 | `row_number()`、`rank()`、`dense_rank()` 要求当前 Task 收到完整分区。全局窗口使用 SINGLE/GATHER，分区窗口使用与窗口键匹配的 HASH。接受 `RANGE UNBOUNDED PRECEDING … CURRENT ROW`，`row_number()` 还可绑定整分区的 `ROWS` 帧。`lag()` 及有偏移量的 frame 会被拒绝。[窗口](../src/plan/node/window.cpp) |
| 集合运算 | `UNION ALL` 的多路输入按显式列映射合并。已对账的 `UNION DISTINCT`、`INTERSECT DISTINCT`、`EXCEPT DISTINCT` 使用聚合形态。`INTERSECT ALL` 与 `EXCEPT ALL` 使用多路 HASH 输入、`row_number()` 和整分区 `count(boolean)`，再按重数谓词过滤。五行 Iceberg 样本覆盖了 NULL 和重复行。[窗口](../src/plan/node/window.cpp) · [差分用例](../deploy/java-reference/verify_projection_suite.py) |

标量函数按完整签名绑定。例如 `least` 和 `greatest` 的现有路径只接受 BIGINT 参数。比较和算术同样由 `call` 进入标量函数入口，再交给运算符绑定校验 `$operator$…` 标识及类型。`CAST` 的现有路径覆盖 INTEGER 到 BIGINT，以及整数或 DECIMAL 到 DECIMAL。JSON 或请求合同错误在 Task 创建时返回 HTTP `400`；已识别但未实现的 Fragment 在注册模式下登记为 `REMOTE_TASK_ERROR` Task 失败。排查顺序见[用 TaskUpdate 定位拒绝原因](../CONTRIBUTING.md#用-taskupdate-定位拒绝原因)。[标量函数](../src/plan/function/scalar.cpp) · [二元运算符](../src/plan/operator/binary.cpp) · [表达式](../src/plan/expression/parser.cpp)

表达式、运算符、标量函数、聚合函数、窗口、类型和计划节点的逐项白名单见[计划能力矩阵](capability-matrix.md)。该矩阵区分“支持”“条件支持”“中间状态”和“拒绝”，避免把 DuckDB 自带函数或 TPC-H 中出现过的形态误写成完整 Trino 兼容。
