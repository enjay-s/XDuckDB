# 企业发布准出清单

本文把 DuckWorker 从“公开 CI 可演示”到“企业生产替换 TrinoWorker”的验收条件拆成独立 Gate。能力说明见[兼容性矩阵](compatibility.md)，协议合同见 [HTTP 接口](api.md)和[架构合同](architecture.md)，部署与回滚见[运维指南](operations.md)，安全漏洞处置见[安全政策](../SECURITY.md)。供应链 SBOM、依赖清单和审计入口由独立 owner 维护，本文只定义准出 Gate，不把尚未进入当前提交的文档作为已发布事实源。

## 当前判定

当前状态是 `PARTIAL`。DuckWorker 已能在冻结的 Trino 484 专用只读集群中承担多数 TPC-H 和 Iceberg v2/Parquet 查询形态，并具备 TaskUpdate、Direct Exchange、Page 编解码、结果缓冲、HTTPS、停机排空和故障分类合同。公开 CI、Artifact、本地 CTest 和差分证据可以证明特定 SHA 在特定测试拓扑中的行为，不能替代生产环境的跨主机、数据规模、长稳、安全和回滚验收。

已读回的最新远端身份是 `792c5485502a4950e862beb80b32b8158f7ba7e4`（`Record Run96 artifact closeout`），这是 docs-only closeout，相对 Run96 绑定的 `6ef1b8c49d48deaefed8c7429e6479441e00df6a` 只修改 `docs/compatibility.md`、`docs/release-readiness.md` 与 `docs/supply-chain.md`。Run97 [`48733549424`](https://github.com/enjay-s/XDuckDB/actions/runs/48733549424) 已绑定该 SHA。R483/R486 读回公开 Run 页面终态成功，四个 Job `supply-chain`、`java-reference`、`native-compose` 与 `test` 均成功；reference、native-compose 与 main/test 三件 Artifact 均可见、可下载为 ZIP，页面 digest / ZIP SHA256 分别为 `5036eaa06a683597b5d7166d8f9a4b7e80f4cc8f08d2f9d9831bf18bab86e5bc`、`a9465f166804de2e2cb31eb55269b221c31ed536666e7170d1fb68abb4bc9aef`、`ce61f996c5d7f2ba14f41e9d1f9ba2b0b420916360e04c6107e671c58b77c0eb`，`unzip -t` 均 PASS。

R470/R479/R486 进一步解析三件 ZIP：reference QueryId `20261211_070719_00005_muj5w` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`；native-compose TPC-H SF1 q01–q22 `22/22 PASS`，8 张表 `8,661,245` 行、13 个 Parquet 文件，snapshot readback 全匹配，写拒绝为 `PERMISSION_DENIED`；main/test Artifact 绑定 `worker_source_commit=792c5485502a4950e862beb80b32b8158f7ba7e4`、`worker_source_dirty=false`、Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`，tiny 与 REST/S3 SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory、post-load q06、snapshot readback、probes 和 JDBC/S3 Iceberg 差分通过。因此 `792c548` / Run97 的公开 CI 与三件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN97_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`；企业级整体仍为 `PARTIAL`。

R470/R479/R483/R486 保留为 Run97 过程与闭合证据：R470 闭合 reference，R479 闭合 native-compose，R483 读回整 Run 终态并闭合主 Artifact，R486 复算主 Artifact 内容。证据分别见 `test/detail/duckworker/2026-12-11-r470-run97-live-refresh/summary.md`、`test/detail/duckworker/2026-12-11-r479-run97-live-refresh/summary.md`、`test/detail/duckworker/2026-12-11-r483-run97-terminal-main-artifact/summary.md` 与 `test/detail/duckworker/2026-12-11-r486-run97-main-artifact-content/summary.md`。

R478 在 Run97 内容层闭合后继续复查 final image 与平台保护 owner：Docker client 存在但 daemon 不可连接，`docker buildx ls` default builder 为 `error`，`podman/buildah/nerdctl/skopeo/syft/grype/buildctl/rootlesskit/buildkitd` 均不在 PATH；final image build、image digest、final image SBOM/Grype 与同镜像运行回读仍为 `BLOCKED_ENV/NOT_RUN`。GitHub REST API `rate_limit` 可读但 `core.remaining=0`，branch main 与 rulesets API 均 HTTP `403` rate-limit；本机 `/usr/local/bin/gh` 不是可用 GitHub CLI 鉴权通道，而是内部 bytetree/service-meta 查询入口，不能绕过匿名 rate limit。branch protection、rulesets、required checks、required review、CODEOWNERS review 与 signed commits 仍为 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。当前 build input 边界只观察到仓内三份文档 dirty，Dockerfile/source/workflow/tests 输入无 status/diff 输出。证据见 `test/detail/duckworker/2026-12-11-r478-run97-final-image-platform-recheck/summary.md`。

Run96 / `6ef1b8c` 是前一内容闭合基线，其 Run96 三件 Artifact 已由 R466 闭合；该历史证据不能迁移给 `792c548` 之后的新提交。

最近三件 Artifact 全闭合基线仍是 `abeb8e3316faae184d99a9ce1ff9d55646e03d85`（`Document Run93 artifact closeout`）对应 Run94 [`48718331068`](https://github.com/enjay-s/XDuckDB/actions/runs/48718331068)。R447 在 CST 13:36–13:38 读回 Run94 四个 Job `supply-chain`、`java-reference`、`native-compose` 和 `test` 均为 `completed successfully`；`test` job `149758286096` 的 step 4–14 与 step 16 成功，失败诊断 step 15 按成功路径 `skipped`。三件 Artifact 均已下载、对齐页面 digest、执行 `unzip -t` 并复算内容，因此 `abeb8e3` / Run94 的公开 CI 与三件 Artifact 内容层为 `PASS_LIMITED_SCOPE_RUN94_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`。Run94 的 main/test 结论不能迁移给仍在运行中的 Run95。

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
| 精确提交 CI | 当前 `main` SHA 的四个公开 Job 全部终态成功，而不是仅最近一次历史 Run 成功。 | 当前远端 `f0d0de3` 的 Run93 `48713677606` 已读回 `failed=0`、`completed successfully=7`、`currently running=0`，`supply-chain`、`java-reference`、`native-compose` 与 `test` 均成功。Run92 / `1375273` 是已修复的失败历史，不能迁移为当前结论。因此 `f0d0de3` 精确公开 CI 为 `PASS_LIMITED_SCOPE`。 |
| Artifact 完整性 | 下载 Artifact，校验 ZIP/SHA256 与 GitHub digest，检查 `identity.json` 中源码 SHA、dirty 状态、DuckDB/镜像身份。 | Run93 三件 Artifact 均已校验：reference `16486309677`、native-compose `16487948844`、main/test `16488772903`；ZIP SHA256 分别为 `ba10d78d…97a9d`、`b7ed7785…4c68`、`a67a68da…4000a`，均与页面 digest 一致且 `unzip -t` PASS。main/test identity 为 `worker_source_commit=f0d0de3…`、`worker_source_dirty=false`、Trino `e2d50bb7…`。三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`。 |
| 正确性差分 | 与原版 Trino Java Worker 使用同一 Iceberg 快照比较结果、类型、NULL、重复行和错误类别。 | 已覆盖 TPC-H tiny/SF1/SF10、布尔、删除、schema/partition evolution、集合运算和窗口等；生产数据形态仍需抽样。 |
| 路由证据 | 每个数据 Stage 和 Task 记录实际 Worker、实例、终态、split 数和交换量。 | 单机双 Worker 和 Compose 已验证；跨物理主机待验收。 |
| 协议兼容 | TaskUpdate、output buffers、TaskStatus、Page token、ACK、DELETE、失败头和 JWT/TLS 与 Trino 484 一致。 | 有 Java Page oracle、HTTP 组件测试、token gap 测试和真实 Coordinator 差分。 |
| 资源与背压 | Query/Node Exchange 额度、DuckDB memory limit、spill、RSS、HTTP 副本和 cgroup 口径分别测量。 | 有资源限额和余额回收测试；等资源、等规格和长期内存曲线待补。 |
| 稳定性 | 并发、慢消费者、网络中断、Worker 掉线、Task 取消、SIGTERM/SIGINT、重复 POST 和迟到 DELETE 均有确定终态。 | 多项故障注入和排空测试已通过；完整故障矩阵和长稳泄漏未闭合。 |
| 性能 | 固定快照、硬件、CPU 绑定、缓存、并发和资源配置下与 Java Worker 配对，报告墙钟、CPU、RSS、交换量和 P50/P95/P99。 | 有小型配对和 SF1/SF10 结果；不等同于企业等资源性能准出。 |
| 安全 | JWT、TLS、Exchange peer 白名单、只读访问控制、凭据注入、日志脱敏和私钥扫描通过。 | 有 HTTPS/白名单/写入拒绝测试；生产安全评审、密钥管理和认证审计未闭合。 |
| 供应链 | 源码 SBOM、镜像层 SBOM、漏洞分诊、许可证归集、依赖签名/provenance、镜像 digest 和构建可复现性闭合。 | R439 已刷新到当前 `f0d0de3`：Dockerfile 构建输入当前未观察到源码 dirty，但 Docker daemon 不可用、`syft`/`grype` 不在 PATH；Artifact payload 与 Dockerfile copied inputs 仍只为历史 `PASS_LIMITED_SCOPE`，不能替代 final image；formal VEX / security acceptance 仍 `NOT_ACCEPTED`，Trino 484 findings 仍 `PARTIAL_WITH_FINDINGS`，最终镜像扫描仍 `BLOCKED_ENV/NOT_RUN`。 |
| 发布治理 | 分支保护、required review、CODEOWNERS、CI 必需检查、签名提交、发布说明和回滚演练启用。 | R439 只读复核确认匿名 GitHub API core remaining 为 `0`，repo / branch / branch protection / rulesets 端点 HTTP `403` / rate-limit message；平台层 required review、code-owner review、required checks、rulesets 和签名提交均 `NOT_VERIFIED`。仓内合同不能替代平台强制保护，发布治理为 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。 |
| 灰度与回滚 | 支持按节点摘除、在途 Task 排空、新旧镜像并存、回退到已知 SHA，并验证新查询恢复。 | R385 确认已有本机进程排空/回退和 Compose 换版/回退演练，可作为 `LOCAL_REHEARSAL_PASS/PARTIAL`；生产 canary、流量比例、监控阈值和自动回滚仍 `NOT_RUN`，需人工批准和目标环境证据。 |
| 可观测性 | QueryId、Stage/Task、错误码、exchange timing、资源计数、日志和指标可关联且不含凭据。 | 有 `/v1/xduckdb/metrics`、`/v1/memory`、exchange-timing、503 reason 和 Runner 证据；生产 dashboard、alert、日志关联和 incident collect 演练未在本仓闭合。 |
| 生产 canary 准入 | final image、安全裁决、发布治理、跨主机目标环境、观测阈值和回滚演练全部为 `GO` 后才允许执行。 | Run94 / `abeb8e3` 的公开 CI 与三件 Artifact 内容已闭合为 `PASS_LIMITED_SCOPE`，且该提交相对 `f0d0de3` 只改文档；这不能关闭 final image / platform owner，production canary 仍为 `NO_GO/PARTIAL`。final image identity/SBOM/Grype、安全 VEX / owner acceptance、平台发布保护、跨主机目标环境、观测阈值、回滚演练和 production canary execution 仍需单独闭合。不能用公开 CI、历史本机演练、R405 输入包、clean input observation 或接口合同替代生产 canary 授权。 |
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
