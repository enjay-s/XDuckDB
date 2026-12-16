# 供应链与第三方依赖审计入口

本页给维护者和部署者提供一个固定入口，用来核对 XDuckDB 当前直接依赖、下载完整性、第三方声明和
未闭合的企业级供应链门禁。它不替代完整镜像 SBOM、漏洞修复分诊、许可证扫描或法律审查。

## 运行文件 SBOM 身份门禁

最终镜像包含三份不由 Debian 包管理的自带运行文件：

| 运行文件 | 身份来源 |
|---|---|
| `usr/local/bin/xduckdb-local-worker` | 本仓 CMake Release 产物 |
| `usr/local/lib/libduckdb.so` | 固定 DuckDB `d54cbbe3df17e8e5ce68312f483b4155836112aa` 产物 |
| `usr/local/lib/httpfs.duckdb_extension` | DuckDB `v2.0.0` linux-amd64 扩展，Dockerfile 固定 gzip SHA256 |

CI 使用固定 Syft `v1.54.0` 和仓内 [`.syft.yaml`](../.syft.yaml)。该配置把
`file.metadata.selection` 固定为 `all`，同时保留 SHA1 与 SHA256 摘要，避免默认
`owned-by-package` 范围漏掉手工 `COPY` 到 `/usr/local` 的运行文件。
`SYFT_LICENSE_CONTENT=all` 仍由最终镜像 Job 的环境变量提供。

生成原始 SPDX 后，[`final_image_runtime_sbom_gate.py`](../tests/final_image_runtime_sbom_gate.py)
会在同一 Job 内阻断以下情况：

- 三份运行文件在 SPDX 中缺失或出现多条同名记录；
- 缺少算法为 `SHA256` 的非占位摘要；
- 任一摘要为全零占位值；
- SPDX SHA256 与同一镜像 `docker run sha256sum` 生成的 `runtime-fingerprints.txt` 不一致；
- SPDX 或指纹输入超过有界预算、JSON 重复键或路径不合法。

门禁输出 `xduckdb.final-image-runtime-sbom-gate/v1`，通过时为
`PASS_RUNTIME_SBOM_IDENTITY`，失败时为 `FAIL_RUNTIME_SBOM_IDENTITY`。CLI 退出码约定为
`0` 通过、`1` 身份门禁失败、`2` 输入或结构错误。Workflow 将 JSON 输出到
`runtime-sbom-gate.json`，并生成 `runtime-sbom-gate.sha256`，两个文件均进入最终镜像
Artifact。

SPDX 读取预算为 32 MiB，指纹为 64 KiB。两个入口统一使用
`read_limited_bytes`：以 `O_NOFOLLOW | O_NONBLOCK` 打开末级路径，先在同一描述符上
确认普通文件与大小，再以无缓冲流最多读取 `limit + 1` 字节。超限、短读、大小、
inode 或修改时间漂移均拒绝；所有分支释放描述符。父目录由 CI 工作目录控制，本门禁
不承诺拒绝父目录符号链接，也不以这些检查证明文件来自可信发布方。
输入错误继续返回脱敏类别与 exit `2`，不打印输入路径或底层异常正文。
该约束属于当前本地读取预算修复候选；提交、CI 和新镜像身份须单独验收，不能沿用旧 Run。

```bash
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest \
  tests.final_image_runtime_sbom_gate_test \
  tests.workflow_command_audit_test

PYTHONDONTWRITEBYTECODE=1 python3 tests/final_image_runtime_sbom_gate.py \
  --spdx test/localrun/ci-final-image-supply-chain/final-image.spdx.json \
  --fingerprints test/localrun/ci-final-image-supply-chain/runtime-fingerprints.txt
```

该门禁只证明三份运行文件在 SPDX、镜像指纹和 Artifact 之间具有一致的非占位 SHA256。
它不证明这些文件已经获得 Debian 包归属、完整 package-to-file relationship、依赖关系、
许可证正文接受、漏洞风险接受或 VEX。Run196 的真实最终镜像 SPDX 中，三份文件均只有全零
SHA1 且 relationship 数量为零；新增门禁对该证据复跑返回 `exit 1`，证明门禁不是空转。
本机没有可用 Docker daemon，已完成固定 Syft `v1.54.0` 下载摘要校验、配置解析和 Action
参数传递核对，但真实最终镜像的配置前后 A/B 仍必须由 GitHub CI 重建镜像验证。

## 运行文件 SPDX package owner 绑定

Syft 可以核对文件摘要，却不会把手工 `COPY` 到 `/usr/local` 的三份运行文件自动归入
XDuckDB、DuckDB 或 httpfs 扩展包。Run206 的最终 Artifact 中，三份文件已有一致 SHA256，
但软件包 owner 结构审计为 `0/3`。因此 CI 在许可证正文增强后运行
[`runtime_package_owner_bind.py`](../tests/runtime_package_owner_bind.py)，生成最终
`final-image.enriched.spdx.json` 和 `runtime-owner-binding.json`。

绑定器只消费 `runtime_build_materials.py bind` 校验过的 `build-materials.json`、
`identity.json`、`runtime-fingerprints.txt` 和许可证增强后的 SPDX。它会核对 worker
commit、dirty 状态、image ID、三份运行文件 SHA256、DuckDB commit 和 httpfs 固定提交，
然后新增三个非容器 package，并用 `container CONTAINS owner package` 与
`owner package CONTAINS runtime file` 两条边建立唯一归属。绑定过程不联网、不构建、不
重新解释二进制，也不把新 package 写成 DOCUMENT DESCRIBES 根，避免破坏唯一容器根合同。

CI 的固定顺序为：

1. Syft 生成原始 `final-image.spdx.json`。
2. 运行文件身份门禁核对原始 SPDX 与镜像指纹。
3. 许可证来源归集和正文增强生成 `final-image.license-enriched.spdx.json`。
4. owner 绑定器读取许可证增强结果，生成最终 `final-image.enriched.spdx.json`。
5. 许可证正文门禁审计 owner 绑定后的最终 SPDX。
6. `SHA256SUMS` 和 Artifact 同时保留许可证中间件、最终 SPDX、owner 报告及其摘要。

```bash
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest \
  tests.runtime_package_owner_bind_test \
  tests.runtime_build_materials_test

PYTHONDONTWRITEBYTECODE=1 python3 tests/runtime_package_owner_bind.py \
  --spdx test/localrun/ci-final-image-supply-chain/final-image.license-enriched.spdx.json \
  --materials test/localrun/ci-final-image-supply-chain/build-materials.json \
  --identity test/localrun/ci-final-image-supply-chain/identity.json \
  --fingerprints test/localrun/ci-final-image-supply-chain/runtime-fingerprints.txt \
  --output-spdx test/localrun/ci-final-image-supply-chain/final-image.enriched.spdx.json \
  --output-report test/localrun/ci-final-image-supply-chain/runtime-owner-binding.json
```

绑定报告固定标记 `legal_acceptance=NOT_ASSESSED`、
`build_provenance=NOT_AUTHENTICATED` 和 `transitive_coverage=NOT_ASSESSED`。该步骤关闭的是
三份直接运行文件的确定性 package-to-file 结构归属，不认证上游版本真实性、构建者签名、
传递依赖完整性或法律接受。Run206 原始 Artifact 只能用于离线回放；新绑定合同必须由新提交的
GitHub Run 和新 Artifact 复验，不能把本地回放结果迁移给未运行的 CI。

## 许可证正文完整性门禁

最终镜像扫描固定使用 Syft `v1.54.0` 并显式设置 `SYFT_LICENSE_CONTENT=all`。
原始 Syft SPDX 只作为不可变扫描证据，[来源归集脚本](../tests/final_image_license_sources.py)
从同一冻结镜像只读提取 dpkg 清单、每个包的 `copyright` 和 `common-licenses`；
[增强脚本](../tests/final_image_license_enrich.py) 生成独立的增强 SPDX 与映射 JSON；
[正文门禁](../tests/final_image_license_gate.py) 只检查增强后的 SPDX。

```bash
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest tests.final_image_license_gate_test
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest tests.final_image_license_sources_test
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest tests.final_image_license_enrich_test
python3 tests/final_image_license_gate.py \
  test/localrun/ci-final-image-supply-chain/final-image.enriched.spdx.json
```

来源归集先执行 `--dry-run`，再用 `--apply` 独占创建 JSON。它绑定 SPDX 中的 purl、
版本、架构、SPDX 文件 SHA256、镜像 identity 和 `dpkg/status`，任何版本、摘要或包集合
不一致都 fail closed。增强器保留原始 SPDX，不原地改写 Syft 报告；新引用按
`package SPDXID + original ref + source block digest` 生成稳定 ID，映射写入独立
`license-enrichment.json`。

增强器先交叉校验 bundle 中记录的原始 SPDX SHA256、包名、版本、架构、purl、
copyright 路径和每个来源文件的 SHA256。任何一项与 SPDX 或归集结果不一致都会
fail closed，避免增强输入在归集后被替换为另一个包版本或另一组正文。

映射只接受精确标签、显式路径和代码中固定且文件真实存在的标准别名。标签比较保留
版本号、加号和条款数，`GPL-2`、`GPL-2+`、`GPL-3`、`BSD-2-clause` 与
`BSD-3-clause` 不做模糊等价。DEP-5 段内的独立授权条件会与它引用的公共许可证正文
同时保留；只含指路句且目标缺失时拒绝。正文或 `Comment` 给出的
`common-licenses` 路径会被递归跟踪，最大深度为 8，并检测引用环。中间文件仍是
指路句时必须继续找到最终正文，不能把指路句当成完整许可证。

`GFDL-3` 到 `usr/share/common-licenses/GFDL-1.3` 是显式固定映射，仍要求该文件
存在且 checksum 匹配。`GPL`、`LGPL`、`GFDL` 无版本路径按冻结镜像中的 Ubuntu
符号链接摘要归集；workflow 使用 `tar --dereference`，bundle 保存目标文件正文和摘要。
hash 型 `LicenseRef-<sha256>` 直接绑定对应 `copyright` 原始字节。版权声明、copyright
全文或未知同族名称不能替代缺失的许可证正文。未知许可证名称找不到精确段、显式引用
或真实公共文件时 fail closed。

门禁只读输入，输出 JSON 计数和输入 SHA256：exit `0` 表示 `PASS_LIMITED_SCOPE`，
exit `1` 表示正文完整性 `FAIL`，exit `2` 表示结构、读取或资源边界 `ERROR`。
它拒绝空/占位自定义正文、未定义引用、重复标识符、缺少许可证断言的实际包，以及畸形、
重复键、超限或非标准 JSON。package、file 和许可信息数组中的本地引用均检查；
外部 `DocumentRef` 没有正文随本报告提供，当前拒绝。仅被文档明确描述的唯一
`CONTAINER` 聚合项允许没有许可证断言，不能按名称跳过普通依赖。
报告读取上限为 32 MiB、package 上限 20000、每个其他数组上限 100000、表达式上限
16384 字符与 32 层括号；超限不静默截断。stdout 不含包名、许可证正文或输入路径。

workflow 使用 `pipefail` 保留门禁的非零退出码，没有 `continue-on-error`；
在未取消时，即使前一个漏洞步骤失败也尝试许可证检查，并通过 `always()` 上传
原始 SPDX、增强 SPDX、来源 bundle、映射 JSON、checksum 和来源 tar。原始 SPDX
保持不变。
此门禁不认证 SPDX 标准许可证名称、许可证语义、法律义务、包覆盖率或 provenance；
结构合法且有正文不能替代人工许可证和安全裁决。

Run193 原始报告 `final-image.spdx.json` 的输入 SHA256 为
`fcfb993c0d0497ef62a5536aa5bf455b25fe20bb829afb8d7b0865c638f2952b`，严格门禁
复算结果为 `FAIL`，包含 65 条 `missing_license_text`，影响 67 个包。为验证增强链路，
已在本机临时 Docker daemon 中按 Run193 SPDX 的 94 个 Debian 包、版本和架构重建只读
来源集合；`dpkg/status` 与 SPDX inventory 完全一致，当前归集器输出 107 个来源文件，
其中包括 3 个 Ubuntu 无版本公共许可证符号链接别名，全部摘要匹配。最终严格映射复算
生成 141 个自定义许可证正文引用，`license-content-gate.json` 为
`PASS_LIMITED_SCOPE`，`packages_checked=94`、`files_checked=2402`、
`packages_with_unavailable_custom_text=0`。

该复算的增强 SPDX SHA256 为
`f425d65503aafaf0f43236e366538f3494679321ab863928ad016d4c76b23100`，映射摘要
SHA256 为 `990fe89f47b460eff02b4bf2e9818a2a5376534cdfddd69dd7c1e3b1e85b8cec`，
门禁摘要 SHA256 为 `a03f7d727d6b95a49fd0cb6398b9602ac43852136d06411371ba48a49b494667`。
来源绑定计数为 130 条精确 DEP-5 段、28 条显式公共许可证正文、19 条固定别名、
8 条 hash 原文和 1 条精确 `public-domain` 公共领域声明。早期同族聚合和 copyright
全文兜底已撤销，不能迁移到当前合同。该结果只绑定 Run193 Artifact 与受控重建来源，
不替代新提交后的 GitHub Run；新 workflow 必须在自己的冻结镜像中完成同样闭环并读回
`license-content-gate.json`。

## 当前基线

最新已完成公开 CI、四件 Artifact 严格语义闭合和源码隐私门禁验证的当前身份是 Run226 / `c11bd6d5b3b3ebee5276974b6955671ec5a8fa3f`。2026-12-16 08:28–08:59 CST 已读回 Run226 公开 HTML、五个 Job、四件 Artifact digest、ZIP 完整性、包内 identity、严格语义复算、final image identity/checksum、Grype 报告、许可证门禁和运行文件 owner 绑定；终态摘要于 08:58:40 CST 捕获，深验结果于 08:59:40 CST 落盘，09:01 CST 专用 SSH 再次读回 GitHub `main=c11bd6d`，新鲜 Actions 页 `totalCount=226`。结构化结果为 `PASS_RUN226_ARTIFACT_SEMANTIC_SCOPE`，供应链内容层状态为 `PASS_LIMITED_SCOPE_RUN226_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`。Run226 Job 耗时为 `supply-chain 26s`、`test 28m 20s`、`native-compose 19m 32s`、`final-image-supply-chain 23m 55s`、`java-reference 1m 20s`，Run 页面总时长 `28m 24s`。

Run226 final-image Grype `0.97.1` 为 65 matches，Critical/High 为 0，Medium `56`、Low `7`、Negligible `2`，修复状态为 `not-fixed=48`、`wont-fix=17`。Raw license gate 检查 94 packages、3847 files、65 个自定义 license references，仍有 57 个 license text 缺失；enriched license gate 覆盖 97 packages、3847 files、141 个自定义 license references，结果为 `PASS_LIMITED_SCOPE`。Run226 image ID 为 `sha256:5ec46cfa39884799874a31d7c38b893451382980a2ee075cc9d6606ba1e28b4b`，Artifact 内 image tar SHA256 为 `4d6344a8d3aaee0572db5d450234c2daa2eae5885f2a8686486ddc4af6d59739`，`source_drift=false`。Run226 四件 Artifact ID 为 `16946048286`、`16949087055`、`16948272679`、`16949531172`，ZIP SHA256 与页面 digest 一致。该结论只绑定 `c11bd6d`，不能迁移给本轮文档提交或后续 Run。Run225 / `4e5f953`、Run224 / `39694cd`、Run223 / `6c20586`、Run222 / `964192e`、Run209 / `5eabbea`、Run208 / `e8d506c`、Run191 / `aeb20ac`、Run190 / `e78510c`、Run189 / `2482cce`、Run188 / `8e45279`、Run182 / `769db7b` 保留为相邻或较早严格闭合基线。

Run226 的运行时 owner 绑定为 `3/3`，三个运行文件分别归属 `XDuckDB`、`DuckDB` 和 `DuckDB httpfs extension`，运行文件 SHA256 与 Artifact 内 SBOM 声明一致。`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`，因此该结果不证明签名构建者、法律接受或完整传递依赖覆盖。企业级 formal VEX / security acceptance、raw SPDX 许可证正文闭合、SPDX `NOASSERTION` 与 provenance 审查、认证保护、跨主机验证、production canary、滚动升级/回滚演练和生产 dashboard/alert/on-call 仍未闭合。

最新已完成公开 CI、四件 Artifact 严格语义闭合和源码隐私门禁验证的当前身份是 Run225 / `4e5f9535f29bd89a8f32ad8e97161a65f26009fe`。2026-12-16 07:46–08:17 CST 已读回 Run225 公开 HTML、五个 Job、四件 Artifact digest、ZIP 完整性、包内 identity、严格语义复算、final image identity/checksum、Grype 报告、许可证门禁和运行文件 owner 绑定；终态摘要于 08:16:14 CST 捕获，深验 apply 结果于 08:17 CST 落盘，08:20:49 CST 专用 SSH 再次读回 GitHub `main=4e5f953`，新鲜 Actions 页 `totalCount=225`。结构化结果为 `PASS_RUN225_ARTIFACT_SEMANTIC_SCOPE`，供应链内容层状态为 `PASS_LIMITED_SCOPE_RUN225_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`。Run225 Job 耗时为 `supply-chain 24s`、`test 28m 45s`、`native-compose 25m 55s`、`final-image-supply-chain 24m 56s`、`java-reference 1m 16s`，Run 页面总时长 `28m 49s`。

Run225 final-image Grype `0.97.1` 为 65 matches，Critical/High 为 0，Medium `56`、Low `7`、Negligible `2`，修复状态为 `not-fixed=48`、`wont-fix=17`。Raw license gate 检查 94 packages、3847 files、65 个自定义 license references，仍有 57 个 license text 缺失；enriched license gate 覆盖 97 packages、3847 files、141 个自定义 license references，结果为 `PASS_LIMITED_SCOPE`。Run225 image ID 为 `sha256:1a281fcaa848e0a0a1163f05b72c11cb1bcc4609a7b4b059560df5612f5c0d13`，Artifact 内 image tar SHA256 为 `51c4b9c6492f0091eb78844b99fc4b909d5e0b3c0cd28927757247888cf93f99`，`source_drift=false`。Run225 四件 Artifact ID 为 `16944176614`、`16945901590`、`16943889867`、`16946061111`，ZIP SHA256 与页面 digest 一致。该结论只绑定 `4e5f953`，不能迁移给本轮文档提交或后续 Run。Run224 / `39694cd`、Run223 / `6c20586`、Run222 / `964192e`、Run209 / `5eabbea`、Run208 / `e8d506c`、Run191 / `aeb20ac`、Run190 / `e78510c`、Run189 / `2482cce`、Run188 / `8e45279`、Run182 / `769db7b` 保留为相邻或较早严格闭合基线。

Run225 的运行时 owner 绑定为 `3/3`，三个运行文件分别归属 `XDuckDB`、`DuckDB` 和 `DuckDB httpfs extension`，运行文件 SHA256 与 Artifact 内 SBOM 声明一致。`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`，因此该结果不证明签名构建者、法律接受或完整传递依赖覆盖。企业级 formal VEX / security acceptance、raw SPDX 许可证正文闭合、SPDX `NOASSERTION` 与 provenance 审查、认证保护、跨主机验证、production canary、滚动升级/回滚演练和生产 dashboard/alert/on-call 仍未闭合。

Run224 / `39694cdca00f6fdfa71809791211d6e7332a0b94` 保留为相邻完整供应链 Artifact 闭合基线；其结构化结果为 `PASS_RUN224_ARTIFACT_SEMANTIC_SCOPE`，但 Run224 的镜像、Artifact ID、digest、QueryId 和扫描结果不能迁移给 Run225 或后续身份。

Run223 / `6c20586`、Run222 / `964192e`、Run209 / `5eabbea`、Run208 / `e8d506c`、Run191 / `aeb20ac`、Run190 / `e78510c`、Run189 / `2482cce`、Run188 / `8e45279`、Run182 / `769db7b` 保留为相邻或较早严格闭合基线。

Run224 的 enriched/owner-bound SPDX 三个运行文件分别归属 `XDuckDB`、`DuckDB` 和 `DuckDB httpfs extension`，owner 绑定为 `3/3`。`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`，因此该结果不证明签名构建者、法律接受或完整传递依赖覆盖。企业级 formal VEX / security acceptance、raw SPDX 许可证正文闭合、SPDX `NOASSERTION` 与 provenance 审查、认证保护、跨主机验证、production canary、滚动升级/回滚演练和生产 dashboard/alert/on-call 仍未闭合。

Run223 / `6c205861526f545832879b78b967b6910bbc0305` 保留为相邻完整供应链 Artifact 闭合基线；其结构化结果为 `PASS_RUN223_ARTIFACT_SEMANTIC_SCOPE`，但 Run223 的镜像、Artifact ID、digest、QueryId 和扫描结果不能迁移给 Run224 或后续身份。

Run209 / `5eabbea256357c078196c92ae66fec3a1504f5d5` 保留为相邻完整供应链 Artifact 闭合基线；其结构化结果为 `PASS_RUN209_ARTIFACT_SEMANTIC_SCOPE`，但 Run209 的镜像、Artifact ID、digest、QueryId 和扫描结果不能迁移给 Run222 或后续身份。

2026-12-15 14:45–14:55 CST 已读回 Run208 公开 HTML、五个 Job、四件 Artifact digest、ZIP 完整性、包内 identity、严格语义复算、final image identity/checksum、Grype 报告、SPDX 统计和运行文件 owner 绑定；结构化结果为 `PASS_RUN208_ARTIFACT_SEMANTIC_SCOPE`，供应链内容层状态为 `PASS_LIMITED_SCOPE_RUN208_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`。Run208 Job 耗时为 `supply-chain 21s`、`test 36m 22s`、`native-compose 17m 31s`、`final-image-supply-chain 18m 43s`、`java-reference 1m 17s`。

Run208 final-image Grype `0.97.1` 为 69 matches，Medium `60`、Low `7`、Negligible `2`，修复状态为 `not-fixed=52`、`wont-fix=17`；当前深验提取字段没有 Critical/High 计数，不能把 Run191 的 `0/0` 迁移到 Run208。原始 Syft SPDX 记录 95 packages、3847 files、2915 relationships，其中 84 个 package 的 `licenseConcluded` 为 `NOASSERTION`；enriched SPDX 增加 3 个运行文件 owner package，记录为 98 packages、3847 files、2921 relationships。Run208 image ID 为 `sha256:c5b174e7b717f72cd015808ffc5b04170f363f62884e22157a92a32f2c54c882`，Artifact 内 image tar SHA256 为 `2b83c278927707dc299b721562340ecdb1e0d23f4fd205b9409d7d6ab26c16b5`。Run208 四件 Artifact ID 为 `16848343754`、`16851010903`、`16849143291`、`16850017692`，ZIP SHA256 与页面 digest 一致。该结论只绑定 `e8d506c`，不能迁移给本轮文档提交或后续 Run。Run191 / `aeb20ac`、Run190 / `e78510c`、Run189 / `2482cce`、Run188 / `8e45279`、Run182 / `769db7b` 保留为相邻或较早严格闭合基线。

Run208 的 raw Syft SPDX 运行文件 owner 为 `0/3`，这是 owner 绑定前的中间产物；最终 enriched/owner-bound SPDX 的三个运行文件分别归属 `XDuckDB`、`DuckDB` 和 `DuckDB httpfs extension`，owner 绑定为 `3/3`。`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`，因此该结果不证明签名构建者、法律接受或完整传递依赖覆盖。企业级 formal VEX / security acceptance、SPDX `NOASSERTION` 许可证与 provenance 审查、认证保护、跨主机验证、production canary、滚动升级/回滚演练和生产 dashboard/alert/on-call 仍未闭合。

Run191 / `aeb20acb1df534446b4b6c3667d0c3ab8de40494` 保留为相邻完整 Artifact 闭合基线；其 Grype 为 Critical/High `0/0`，image ID 为 `sha256:f7eda29ca1f21b19ba4ffb3c82613195de8dc2bb6be56a9b3d14394eaec87de2`，image tar SHA256 为 `312350832040113c93b6211312db7714ffcbfc1c68ae97dfa38e68dd8c4772b2`。Run191 结论不能迁移给 Run208。Run190 / `e78510c96663a97a55226816f92d137a17c74f90` 同样保留为历史基线，其 image ID 为 `sha256:d4b240aa7f8f7fc1ee4ac4d98b039c92ba71d78a2466a3d1a4c12331eddce267`，image tar SHA256 为 `8f00553e9a9f4fe15b66e3e3c2a00905cb889b652022ed82c5df6df3e1d9518f`。

Run182 / `769db7bd8030a4c24ba2b9fc5449b07952551b63` 是包含新增源码隐私 Gate 的历史严格闭合基线。本轮已冻结 Run182 [`49219825537`](https://github.com/enjay-s/XDuckDB/actions/runs/49219825537) 公开 HTML，五个 Job 全部成功，Run 页面总时长 `27m 59s`，页面 Job 耗时为 `supply-chain` 24s、`test` 30m 40s、`native-compose` 20m 32s、`final-image-supply-chain` 20m 59s、`java-reference` 1m 18s，终态页 SHA256 为 `f649d7197508a2b05e550ff5455705c99933f68c5fd19765cf4f1696e056a6bd`。本轮已完成 final-image supply-chain、reference、main/test、native-compose 的精确 Artifact ID 下载、SHA256、ZIP 完整性、包内 identity、严格语义复算、final image identity/checksum 一致性、Critical/High Grype gate、SPDX 统计、全 Artifact 敏感模式复扫，以及新增隐私步骤的真实 Runner 成功读回，结构化结果为 `ERROR_COUNT=0`、`PASS_RUN182_ARTIFACT_SEMANTIC_SCOPE`，因此该身份供应链内容层状态为 `PASS_LIMITED_SCOPE_RUN182_PUBLIC_CI_FOUR_ARTIFACT_PRIVACY_GATE_AND_STRICT_SEMANTIC_RECHECK`。Run182 final-image Grype 为 Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37` 个，修复状态为 `not-fixed=52`、`wont-fix=17`。Syft SPDX 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license，Syft 版本为 `1.54.0`、Grype 版本为 `0.97.1`。Critical/High gate 复跑通过。Run182 image ID 为 `sha256:3f199a66e5adb42ef4cf2318b0baa85b7441e7147481ad2231e8db4aabbf292f`，image tar SHA `6878f15224d54a1582f6ebe7b8f9dd16c7d90cf4f91b1cd5fc918be6baef1083` 是 Artifact 内 `identity.json`、`image-tar.sha256` 与包内保留文件复算一致的证据，不等同于本机重新构建镜像。Run181 / `7bb07a4`、Run180 / `b9dea3d`、Run179 / `4ab69d0` 及更早 Run 为相邻严格闭合基线，Run181 和 Run180 的镜像、语义与 Artifact 结果见下方基线表。Run156/Run157 是已由 Run158–Run190 覆盖的失败修复链。企业级 formal VEX / security acceptance、SPDX `NOASSERTION` 许可证与 provenance 审查、认证读回的平台保护、跨主机验证、production canary、滚动升级/回滚演练和生产 dashboard/alert/on-call 仍未闭合。

| 基线 | 精确身份与闭合证据 |
|---|---|
| XDuckDB Run226 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype、许可证门和历史红叉复核 | `main@c11bd6d5b3b3ebee5276974b6955671ec5a8fa3f`（`docs: Record Run225 artifact acceptance`。Run226 [`49683623384`](https://github.com/enjay-s/XDuckDB/actions/runs/49683623384) 公开 HTML 终态五个 Job 全部成功，总时长 `28m 24s`，Job 耗时 `supply-chain 26s`、`test 28m 20s`、`native-compose 19m 32s`、`final-image-supply-chain 23m 55s`、`java-reference 1m 20s`。reference ID `16946048286`、ZIP SHA256 `143b16ac3ed087c885a92ce1dcad1a0bf67dc74b247f8e76be1f8b0ceefd0834`，QueryId `20261216_002919_00005_dceus`。iceberg ID `16948272679`、ZIP SHA256 `d8965182c16c6971aa2d2110ca2010dd384da823f7aa8f5065c578c3057bcdcc`。native-compose ID `16949087055`、ZIP SHA256 `a799f3abc59ee9575bacac05cceb922807e4aafdd7e50ff41b2b5c772f239f2b`。final-image ID `16949531172`、ZIP SHA256 `91d1dec1ac5608a49198eaa5c74750eebfee6eedc107d544e773f5c1b292f337`。复算结果为 `PASS_RUN226_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:5ec46cfa39884799874a31d7c38b893451382980a2ee075cc9d6606ba1e28b4b`，Artifact 内 image tar SHA256 `4d6344a8d3aaee0572db5d450234c2daa2eae5885f2a8686486ddc4af6d59739`，Grype 65 matches、Critical/High 0、Medium 56、Low 7、Negligible 2、`not-fixed=48`、`wont-fix=17`；Raw license gate `FAIL` 且缺 57 个 license text，enriched license gate `PASS_LIMITED_SCOPE`；`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`。完整历史失败口径为 24 个 Run，最新红叉为 Run204 / `40ed39c`，Run205–Run226 已连续成功。状态为 `PASS_LIMITED_SCOPE_RUN226_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run225 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype、许可证门和历史红叉复核 | `main@4e5f9535f29bd89a8f32ad8e97161a65f26009fe`（`docs: Record Run224 artifact acceptance`。Run225 [`49677080898`](https://github.com/enjay-s/XDuckDB/actions/runs/49677080898) 公开 HTML 终态五个 Job 全部成功，总时长 `28m 49s`，Job 耗时 `supply-chain 24s`、`test 28m 45s`、`native-compose 25m 55s`、`final-image-supply-chain 24m 56s`、`java-reference 1m 16s`。reference ID `16944176614`、ZIP SHA256 `0dfac411634a0bc0f200ad33bfb5b19981ae5f118491d2bcc302cb4b9af89f5c`，QueryId `20261215_234759_00005_ust35`。iceberg ID `16943889867`、ZIP SHA256 `1f62df683d7841849a81dfdddb7be94d26453af37044962de594fd6c788e9ab2`。native-compose ID `16945901590`、ZIP SHA256 `eada96728f03252c7bde8074870b3b7d9075f35eb0eb17acc89984b3cbadbfdc`。final-image ID `16946061111`、ZIP SHA256 `d250b8165ae438e1d965768ffd1809adb6650a2cc532131b48230abd77e5a287`。复算结果为 `PASS_RUN225_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:1a281fcaa848e0a0a1163f05b72c11cb1bcc4609a7b4b059560df5612f5c0d13`，Artifact 内 image tar SHA256 `51c4b9c6492f0091eb78844b99fc4b909d5e0b3c0cd28927757247888cf93f99`，Grype 65 matches、Critical/High 0、Medium 56、Low 7、Negligible 2、`not-fixed=48`、`wont-fix=17`；Raw license gate `FAIL` 且缺 57 个 license text，enriched license gate `PASS_LIMITED_SCOPE`；`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`。完整历史失败口径为 24 个 Run，最新红叉为 Run204 / `40ed39c`，Run205–Run225 已连续成功。状态为 `PASS_LIMITED_SCOPE_RUN225_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run224 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype、许可证门和历史红叉复核 | `main@39694cdca00f6fdfa71809791211d6e7332a0b94`（`docs: Record Run223 artifact verification`。Run224 [`49670176432`](https://github.com/enjay-s/XDuckDB/actions/runs/49670176432) 公开 HTML 终态五个 Job 全部成功，总时长 `29m 15s`，Job 耗时 `supply-chain 23s`、`test 29m 11s`、`native-compose 20m 33s`、`final-image-supply-chain 25m 17s`、`java-reference 1m 15s`。reference ID `16941151218`、ZIP SHA256 `baeda00b6b10c756311ad08820138a42965f6573adb332a6d290ec79b10fa756`，QueryId `20261215_230658_00005_qafx3`。iceberg ID `16943281539`、ZIP SHA256 `a65546f4e3972e0b7d8de2a625d46af78df57066fae14dc8907f2d8b9c3c9ee2`。native-compose ID `16943010833`、ZIP SHA256 `e1a601d327e00737423f64ed25384a47afae72e984748ddde9a84ad84dd714be`。final-image ID `16942943436`、ZIP SHA256 `4bbba84c21079eb6256f9c96e0b9ed96777dd1c0011096b06a9c6cdb75f4cf7c`。复算结果为 `PASS_RUN224_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:4aba4f473e76ed86944032ce1b72a7ea4d6e65c47219c42e675b335790d14b8b`，Artifact 内 image tar SHA256 `417aeee14518d4593e8eb5c3727ee16fc8c20aec6a7eedc4d389c285b1fe7b6c`，Grype 65 matches、Critical/High 0、Medium 56、Low 7、Negligible 2、`not-fixed=48`、`wont-fix=17`；Raw license gate `FAIL` 且缺 57 个 license text，enriched license gate `PASS_LIMITED_SCOPE`；`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`。完整历史失败口径为 24 个 Run，最新红叉为 Run204 / `40ed39c`，Run205–Run224 已连续成功。状态为 `PASS_LIMITED_SCOPE_RUN224_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run223 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype、许可证门和历史红叉复核 | `main@6c205861526f545832879b78b967b6910bbc0305`（`docs: Record Run222 artifact acceptance`。Run223 [`49662521597`](https://github.com/enjay-s/XDuckDB/actions/runs/49662521597) 公开 HTML 终态五个 Job 全部成功，总时长 `29m 4s`，Job 耗时 `supply-chain 22s`、`test 29m 1s`、`native-compose 20m 1s`、`final-image-supply-chain 19m 23s`、`java-reference 1m 16s`。reference ID `16937029962`、ZIP SHA256 `a189b355ea0556738b5d3d02191d2dbc78ff18a16625ad0601cba6611d86e0ff`，QueryId `20261215_222440_00005_huzpn`。iceberg ID `16940830672`、ZIP SHA256 `c81bd9a79ec7d141270e9cb3417a67c903a9fb0d1a4832fa541bae3aa14a1a2b`。native-compose ID `16939416272`、ZIP SHA256 `76db0d29df5c8349c085e72355391fb7cca06cda495a4159be38da6d9c14e13f`。final-image ID `16936819946`、ZIP SHA256 `5ce8f97c503685f73ad1fe69e410a13c4d0fdef8fd18e359f6e8030a00edd624`。复算结果为 `PASS_RUN223_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:4d4039727286e0ccb5af3791fc4b2d8920771c6e3a08ef6e009308d2a58271c3`，Artifact 内 image tar SHA256 `43648a7620e512463a809dc1f0a8a6044910a15d48fd3986f90bbd65e6351524`，Grype 65 matches、Critical/High 0、Medium 56、Low 7、Negligible 2、`not-fixed=48`、`wont-fix=17`；Raw license gate `FAIL` 且缺 57 个 license text，enriched license gate `PASS_LIMITED_SCOPE`；`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`。完整历史失败口径为 24 个 Run，最新红叉为 Run204 / `40ed39c`，Run205–Run223 已连续成功。状态为 `PASS_LIMITED_SCOPE_RUN223_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run222 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype、许可证门和历史红叉复核 | `main@964192eed4c5fc0dc6163caed8eb4b68e58028ad`（`Guard window function signatures`。Run222 [`49651374643`](https://github.com/enjay-s/XDuckDB/actions/runs/49651374643) 公开 HTML 终态五个 Job 全部成功，总时长 `28m 38s`，Job 耗时 `supply-chain 15s`、`test 28m 35s`、`native-compose 26m 0s`、`final-image-supply-chain 25m 44s`、`java-reference 1m 17s`。reference ID `16931848042`、ZIP SHA256 `504f71c537e127188d08f47f8be8d8737e7e16ce1261b37e2509e25d8906503b`，QueryId `20261215_212725_00005_5tb9p`。iceberg ID `16934881625`、ZIP SHA256 `0a54cbdd0ff7453d1a0e9c47dd3d3be91512501d14d933dc95ef2f4a0cdc7f25`。native-compose ID `16933573572`、ZIP SHA256 `2e3ffe3910c8da2ea0ad80269b4d68e6a3fcb24bc831f25d8df1682593e717f0`。final-image ID `16932759253`、ZIP SHA256 `4391565d55334253b7b222972b345f95a7440cbef376fe8720cd0018fb6e1491`。复算结果为 `PASS_RUN222_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:dd0297c73cdacbb039e4e8f2f73216bc76402233c13ffd6a2101fa582d7c5392`，Artifact 内 image tar SHA256 `dc6e8e1eed2712c73e7d33cd83fe3e24b836ac1eb731ebb9ae4e2246a3119840`，Grype 65 matches、Critical/High 0、Medium 56、Low 7、Negligible 2、`not-fixed=48`、`wont-fix=17`；Raw license gate `FAIL` 且缺 57 个 license text，enriched license gate `PASS_LIMITED_SCOPE`；`build_provenance=NOT_AUTHENTICATED`、`legal_acceptance=NOT_ASSESSED`。全量历史口径为 Run1–Run222 `222 runs / 198 success / 24 failure`，最近红叉为 Run194、Run197–Run200、Run204，Run205–Run222 已连续成功。状态为 `PASS_LIMITED_SCOPE_RUN222_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run209 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype 报告与历史红叉复核 | `main@5eabbea256357c078196c92ae66fec3a1504f5d5`（`docs: Refresh Run208 readiness identity`。Run209 [`49488078820`](https://github.com/enjay-s/XDuckDB/actions/runs/49488078820) 公开 HTML 终态五个 Job 全部成功，总时长 `31m 46s`，Job 耗时 `supply-chain 25s`、`test 28m 14s`、`native-compose 31m 42s`、`final-image-supply-chain 20m 17s`、`java-reference 1m 17s`。reference ID `16853529183`、ZIP SHA256 `9422ecfee99e607c6989c005c20cd558f308bb0108a06914f53a9f7ef60b4725`，QueryId `20261215_072816_00005_9zamn`。main/test ID `16855972128`、ZIP SHA256 `81894008b98bfdfc9f6c2368712596869dc411af976c5190754d46ff057f7ade`。native-compose ID `16856905223`、ZIP SHA256 `3dfd778fef0764f985b216384f30d07bc226648c4f2b6429572e4938211a5c33`。final-image ID `16855467380`、ZIP SHA256 `d7e1b67981b39bb5654557ea88fe7e9d595c9cb091d3fc6d146fa52259433c3e`。复算结果为 `PASS_RUN209_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:06fa4ecf97043ec225966ba1a2848998b5d2b11009a827cf2fc9a77cc4e9bde6`，Artifact 内 image tar SHA256 `9c4567a8603e86a5013a5b8250ff742a253eb4eb2f4be12c6fa34cad81097092`，Grype 65 matches、Medium 56、Low 7、Negligible 2、`not-fixed=48`、`wont-fix=17`；原始 SPDX 95 packages、3847 files、2915 relationships、84 个 `NOASSERTION` package，enriched owner SPDX 为 98 packages、3847 files、2921 relationships，三个运行文件 owner `3/3`。全量历史口径为 Run1–Run209 `209 runs / 185 success / 24 failure`，最近红叉为 Run194、Run197–Run200、Run204，Run201–Run203 与 Run205–Run209 已覆盖。状态为 `PASS_LIMITED_SCOPE_RUN209_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run208 已闭合基线 / 四件 Artifact、严格语义、运行文件 owner、Grype 报告与历史红叉复核 | `main@e8d506c6429d873e639a74826789d75ac0ecaea9`（`Add configuration documentation contract gate`。Run208 [`49474750718`](https://github.com/enjay-s/XDuckDB/actions/runs/49474750718) 公开 HTML 终态五个 Job 全部成功，总时长 `36m 25s`，Job 耗时 `supply-chain 21s`、`test 36m 22s`、`native-compose 17m 31s`、`final-image-supply-chain 18m 43s`、`java-reference 1m 17s`。reference ID `16848343754`、ZIP SHA256 `d7f0e3531527e8149eb9262a14bc38e1a3da280cc2a873d88c0090f267eed1d0`，QueryId `20261215_055520_00005_t2g4y`。main/test ID `16851010903`、ZIP SHA256 `f77ce807ea3b16a2b09f78df8d8c013becc437c459a7c0c3840d22d8a3b69866`。native-compose ID `16849143291`、ZIP SHA256 `83da353603d40ea40077623723c9afc0d4bd93b95380baf8b9e205efc07b51bd`。final-image ID `16850017692`、ZIP SHA256 `5c415a5264c3ae7b53e497e99ba51417997e1bbade27feeedece4c8c1a4285e4`。复算结果为 `PASS_RUN208_ARTIFACT_SEMANTIC_SCOPE`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:c5b174e7b717f72cd015808ffc5b04170f363f62884e22157a92a32f2c54c882`，Artifact 内 image tar SHA256 `2b83c278927707dc299b721562340ecdb1e0d23f4fd205b9409d7d6ab26c16b5`，Grype 69 matches、Medium 60、Low 7、Negligible 2、`not-fixed=52`、`wont-fix=17`；原始 SPDX 95 packages、3847 files、2915 relationships、84 个 `NOASSERTION` package，enriched owner SPDX 为 98 packages、3847 files、2921 relationships，三个运行文件 owner `3/3`。全量历史口径为 Run1–Run208 `208 runs / 184 success / 24 failure`，最近红叉为 Run194、Run197–Run200、Run204，Run201–Run203 与 Run205–Run208 已覆盖。状态为 `PASS_LIMITED_SCOPE_RUN208_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run191 已闭合基线 / R817 四件 Artifact、严格语义、脱敏、Grype gate 与历史红叉复核 | `main@aeb20acb1df534446b4b6c3667d0c3ab8de40494`（`docs: Refresh Run190 readiness baseline`。Run191 [`49322269116`](https://github.com/enjay-s/XDuckDB/actions/runs/49322269116) 公开 HTML 终态五个 Job 全部成功，Job 耗时 `supply-chain 21s`、`test 27m 28s`、`native-compose 29m 58s`、`final-image-supply-chain 30m 23s`、`java-reference 1m 18s`。reference ID `16774171439`、ZIP SHA256 `a221fc8ec40c94fe4899508fc774dff480cdb576acc5ba15336728665e8eccfa`，QueryId `20261214_153034_00007_233in`。main/test ID `16776670879`、ZIP SHA256 `97489e1d3139cbd3b120d72a2be93fd55c93a98560b5d80c8d9160785ec2a4e0`。native-compose ID `16775067915`、ZIP SHA256 `285329b9203cfa8fc63522eb623d37680644395b71e694c40cc23c9d7f7c0eec`。final-image ID `16776146903`、ZIP SHA256 `d8f4ae183c75a04599107d3aa34325bfd17c469b537da58d7679ad38100954bb`。复算 `ERROR_COUNT=0`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:f7eda29ca1f21b19ba4ffb3c82613195de8dc2bb6be56a9b3d14394eaec87de2`，image tar SHA256 `312350832040113c93b6211312db7714ffcbfc1c68ae97dfa38e68dd8c4772b2`，Grype Critical/High `0/0`，Medium `60`、Low `7`、Negligible `2`、37 CVE、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` licenseConcluded package。R817 全量历史口径为 Run1–Run191 `191 runs / 173 success / 18 failure`，最后失败 Run157 已由 `9fbaf29` 修复，Run158–Run191 连续 34 次成功。状态为 `PASS_LIMITED_SCOPE_RUN191_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run190 已闭合基线 / R815/R816 四件 Artifact、严格语义、脱敏、Grype gate 与历史红叉复核 | `main@e78510c96663a97a55226816f92d137a17c74f90`（`docs: Refresh Run189 artifact readiness identity`。Run190 [`49300989219`](https://github.com/enjay-s/XDuckDB/actions/runs/49300989219) 公开 HTML 终态五个 Job 全部成功，Job 耗时 `supply-chain 30s`、`test 27m 20s`、`native-compose 21m 42s`、`final-image-supply-chain 26m 47s`、`java-reference 1m 23s`。reference ID `16757972565`、ZIP SHA256 `3ae81aa3b227ba6dabc2fe89f949fe49441b37e6bd508cc0409f79048dfaf60a`，QueryId `20261214_134847_00005_6u5h5`。main/test ID `16761687666`、ZIP SHA256 `aca9d11ec2b780efa4b00f8227d71861bd67bed6fa237ad25f85a0bc976b3b81`。native-compose ID `16760746416`、ZIP SHA256 `6453762f83a4247acf5d91cea79fbf859ab9351cfa1eb4f469adf8766990391e`。final-image ID `16761057780`、ZIP SHA256 `77c5362b8cf524c9c7208bccdfff7dbb427ca7ac212b502ccfa53d2bd0826e4c`。复算 `ERROR_COUNT=0`，Tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0 mismatch`，Native Compose `22/22 PASS`、15 组比较通过，Worker-loss 恢复 `6/6 FINISHED`。image ID `sha256:d4b240aa7f8f7fc1ee4ac4d98b039c92ba71d78a2466a3d1a4c12331eddce267`，image tar SHA256 `8f00553e9a9f4fe15b66e3e3c2a00905cb889b652022ed82c5df6df3e1d9518f`，Grype Critical/High `0/0`，Medium `60`、Low `7`、Negligible `2`、37 CVE、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` licenseConcluded package。R816 全量历史口径为 Run1–Run190 `190 runs / 172 success / 18 failure`，最后失败 Run157 已由 `9fbaf29` 修复，Run158–Run190 连续 33 次成功。状态为 `PASS_LIMITED_SCOPE_RUN190_PUBLIC_CI_FOUR_ARTIFACT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run182 已闭合基线 / R757 四件 Artifact、隐私 Gate、严格语义、脱敏与 Grype gate 闭合 | `main@769db7bd8030a4c24ba2b9fc5449b07952551b63`（`Add source privacy gate to supply chain CI`。Run182 [`49219825537`](https://github.com/enjay-s/XDuckDB/actions/runs/49219825537) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `27m 59s`，页面 Job 耗时 `supply-chain` 24s、`test` 30m 40s、`native-compose` 20m 32s、`final-image-supply-chain` 20m 59s、`java-reference` 1m 18s，终态页 SHA256 `f649d719…a6bd`。新增步骤 `阻断公开源码中的凭据与个人目录` 在 GitHub Runner 成功。final-image Artifact ID `16721427859`、ZIP SHA256 `e592a7aa232dd42e483f64de7305d6d384a559f04a32ec175bf4d50eaf0b749b`，image ID `sha256:3f199a66e5adb42ef4cf2318b0baa85b7441e7147481ad2231e8db4aabbf292f`，image tar SHA256 `6878f15224d54a1582f6ebe7b8f9dd16c7d90cf4f91b1cd5fc918be6baef1083`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`。SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16721040024`、ZIP SHA256 `00a54c6d6530b67b5f52434afcf2d65bb6272f0720da4f202cbf031322b0d908`，QueryId `20261214_053106_00005_83she`。main/test ID `16721767476`、ZIP SHA256 `7f2daa6e30f9b38c585fe1ad304198ffb072a0f86b7afa38c01721c54de25fb8`。native-compose ID `16721402594`、ZIP SHA256 `ade71f4cdce69a44737efcbd8dd9019424f098d14a6b0a9986bdd37afaaf368d`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN182_PUBLIC_CI_FOUR_ARTIFACT_PRIVACY_GATE_AND_STRICT_SEMANTIC_RECHECK`。企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run181 已闭合基线 / R756 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@7bb07a4e6ab608bd987d805bfcf90fe578a0107d`（`docs: Record Run180 artifact closeout`。Run181 [`49215081180`](https://github.com/enjay-s/XDuckDB/actions/runs/49215081180) 公开 HTML 终态五个 Job 全部成功，总时长 `27m 50s`，终态页 SHA256 `2adc2998…fc843`。final-image Artifact ID `16719671160`、ZIP SHA256 `d1ea6134e8605d755ca903d3429fe5c7abade2c5d3c2a3e29e2cb4a4f6c9cfc4`，image ID `sha256:01621d3f92f157a1d1971310a50bc87340ae2ad29690d2d27917f86176e4834e`，image tar SHA256 `12666101031869bcea7a664de3cc77938ec564d90dbe70a7a1d9da08aef799a3`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、37 CVE。reference ID `16718199417`、main/test ID `16720400273`、native-compose ID `16719093063`；复算 `ERROR_COUNT=0`，44 个文本文件脱敏 `PASS`。该结论只绑定 `7bb07a4`，不能迁移给 `769db7b` 或 Run182。） |
| XDuckDB Run180 已闭合基线 / R755 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b9dea3de253a8cc71b30abcc7b1b62ce5ec3d734`（`docs: Record Run179 artifact closeout`。Run180 [`49210131719`](https://github.com/enjay-s/XDuckDB/actions/runs/49210131719) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `36m 22s`，页面 Job 耗时 `supply-chain` 18s、`test` 36m 19s、`native-compose` 19m 8s、`final-image-supply-chain` 22m 7s、`java-reference` 1m 20s，终态页 SHA256 `23cf0c77…d51d`。final-image Artifact ID `16717686660`、ZIP SHA256 `15c42c4a505652189c5498df3bfed0308d7e66a1164788ba10af4f68aabdd4bd`，image ID `sha256:3625d27dd5a5b3942e48c1e508d21e88e1aa07a55ba552068c22d930b929e437`，image tar SHA256 `43d319433fcdd51abda84bf534c58f14efd1e45cb7c87f9d1ddc211dd2891ed4`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`。SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16715968579`、ZIP SHA256 `352536493c59073da8803cf4a2eb379bd8f9231289ceef4cf49a3e2f7cbe6343`，QueryId `20261214_040932_00005_rc4x2`。main/test ID `16718276106`、ZIP SHA256 `82ca36fb61bab3e0c6035028bf89e6682fb8bac4864e22d47343fcbb9b9d2caf`。native-compose ID `16717466824`、ZIP SHA256 `22b2c53bc3af1d016f338ed913316f3869f30af21335d2341dc4f13de469027b`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN180_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run179 已闭合基线 / R754 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@4ab69d09e48fc06e412f014614960d754055a7a1`（`docs: Record Run178 artifact closeout`。Run179 [`49206338337`](https://github.com/enjay-s/XDuckDB/actions/runs/49206338337) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `27m 50s`，页面 Job 耗时 `supply-chain` 16s、`test` 27m 47s、`native-compose` 27m 4s、`final-image-supply-chain` 21m 12s、`java-reference` 1m 17s，终态页 SHA256 `7b016057…8dd86`。final-image Artifact ID `16715053611`、ZIP SHA256 `128e82df27173bae1c096bb8b37453260daf53e8092d6970b34f678ae06a5f67`，image ID `sha256:79141ac1b62d159f88fecca40ce77afcab68241ba1344581f852acdd12d98830`，image tar SHA256 `90488e9ec4483eb741e39f49711581fc821d18b38cdf1b73bd36cef79d4110ed`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`。SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16714812851`、ZIP SHA256 `b95d2b95b0b7f7641134b6326d66b2c1c81fb98a52a8f8854837963b33bf7865`，QueryId `20261214_033621_00007_bcquh`。main/test ID `16716251223`、ZIP SHA256 `8351f6577426b8ba9875f2931dd5c740c7ce313bb8b122914a3b20b56449bff0`。native-compose ID `16716350481`、ZIP SHA256 `b988982a3aaf21ac98de101f07d50e72d4fdc628ae290b5c00b7a46190a2a81b`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN179_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run178 已闭合基线 / R753 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@20d80d083827700d7ed92f9a403806721ac8eaf5`（`docs: Record Run177 artifact closeout`。Run178 [`49118871841`](https://github.com/enjay-s/XDuckDB/actions/runs/49118871841) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `31m 43s`，页面 Job 耗时 `supply-chain` 16s、`test` 31m 40s、`native-compose` 29m 29s、`final-image-supply-chain` 24m 25s、`java-reference` 1m 30s，终态页 SHA256 `16c48e0d…4e53d`。final-image Artifact ID `16678789474`、ZIP SHA256 `cde201c07b77bcd5f62a6d0545ff4c6ff135656a658ba8820aaf20bdd8d962dd`，image ID `sha256:240b6b2226f3cdcd9f446d634b3379065b961415747108d8272d9b0c67fd2861`，image tar SHA256 `1518262af9deabc4f552d9c2d2dee4cae23c87d4fe8136b8296b08e2d89a715d`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`。SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16677829314`、ZIP SHA256 `04b9874491d0952c5e79b5b9e63898fe7faa5c3019f75ebae0d7913f994a06e0`，QueryId `20261213_140322_00005_wi3jz`。main/test ID `16680020296`、ZIP SHA256 `098604b741f6851090d11f405a4c5aa78b0123c112a424007e547e15c641c106`。native-compose ID `16679506410`、ZIP SHA256 `b5cd3c0ccdc7a522e7a465c030485d41e0e10c0769aa7da8b59dc805175e1796`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN178_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`。企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run177 已闭合基线 / R675 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@781f09ab065638496a1e734d1fe14d9eda76cc37`（`docs: Record Run176 artifact closeout`。Run177 [`49115475214`](https://github.com/enjay-s/XDuckDB/actions/runs/49115475214) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `28m 2s`，已提取 Job 耗时 `supply-chain` 14s、`test` 27m 59s、`native-compose` 20m 6s、`final-image-supply-chain` 20m 1s、`java-reference` 1m 20s，终态页 SHA256 `d4f9620b…f525d`。final-image Artifact ID `16676964737`、ZIP SHA256 `6df14bc67bf8141f83d9d48f7a55a359ab98fbe70030402a4fb59eab657cf663`，image ID `sha256:601e0ef3f4ce978ad78c1ff459a61a3a6893dfc7a1472dbf4e6d72bf162f2fa0`，image tar SHA256 `166f77f1570ccaef80c996ae550b6810c3f2cf90ab6e5291ab8cadb973c4dd78`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16677330048`、ZIP SHA256 `03ab2fb3df8bc5d0b25efdf2e8ba25f775d2593712c73a9ff6e6b2e1f98cabf4`，QueryId `20261213_132937_00005_cv8pb`；main/test ID `16677364990`、ZIP SHA256 `a3d23009bed0875e600bc347b73719139d8350e775783c490f1d8f459fcc2f1f`；native-compose ID `16677267618`、ZIP SHA256 `a34af160b8965ed467e3af440cce2c332fd1c6e9eb5ec9264b47a5abf9d4936c`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN177_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run176 已闭合基线 / R674 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@2527119495ee43d62d62a87c22b27bf5030c9626`（`docs: Record Run175 artifact closeout`。Run176 [`49111119361`](https://github.com/enjay-s/XDuckDB/actions/runs/49111119361) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `37m 32s`，已提取 Job 耗时 `supply-chain` 16s、`test` 37m 28s、`native-compose` 26m 21s、`final-image-supply-chain` 25m 26s、`java-reference` 1m 16s，终态页 SHA256 `96ba7565…1728e`。final-image Artifact ID `16675667684`、ZIP SHA256 `fc788f57a3a20bba84fae4699fab02fe92b5b36a2b2cc5824ba3bf0163057afd`，image ID `sha256:794c15565b0270e3ffa451a1054a746585b3fab7dadb0246fce8964fdb1f8b10`，image tar SHA256 `550cc2c781eadbd8ea1d71b185bbcfd7cbee07ece8c77a35a9985a2f792a8d15`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16675520054`、ZIP SHA256 `541c16da3e3a457949494351c94ab71a82a3d2b6eaeda9095a3d28c1966f0292`，QueryId `20261213_124550_00005_3pfxc`；main/test ID `16676870834`、ZIP SHA256 `ebbe5d311fda4b92bbe507242421242127fd3f2ec5587a2201ed88ed1160e389`；native-compose ID `16676006816`、ZIP SHA256 `aecb6bdb5d3a8021c4dc25cc674d5d1b606535ecc5376a1645f47243ecfc87a9`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN176_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run175 已闭合基线 / R673 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@da6bbf31ef1673ba1430a7bc34a190ac13405d9f`（`docs: Record Run174 artifact closeout`。Run175 [`49107673998`](https://github.com/enjay-s/XDuckDB/actions/runs/49107673998) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `27m 35s`，已提取 Job 耗时 `test` 27m 32s、`native-compose` 20m 31s、`final-image-supply-chain` 24m 57s、`java-reference` 1m 26s，终态页 SHA256 `73369a0a…6d2082`。final-image Artifact ID `16674557355`、ZIP SHA256 `bfd70891f256d417b3defbad3431fa58a5591bfe80bf20d807254e29f9d039f6`，image ID `sha256:b2114f04c8d0360102cb6d84b0da5efa84f152716c0a492f9d945c9ed7fce063`，image tar SHA256 `197a6bf80c1381ae9c3e23792c85e9a1386f211f51360170f218b7aedd5786d1`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16673318605`、ZIP SHA256 `defd85fa61b283b711481870a3324c896a0c1c44989140f61ff3fc764eb9982a`，QueryId `20261213_121003_00005_zdqwy`；main/test ID `16674801063`、ZIP SHA256 `2708009eb41b667e37b859af365c826781c5ff1099f00677c09120adda31fc75`；native-compose ID `16673933213`、ZIP SHA256 `6fc13cc0b9cc668b5b68d02e9226bc6d09ec299ca056f7d7b18372666e16f0c6`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN175_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run174 已闭合基线 / R672 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@0f971522896d554334cd22697745228fd9d5ac3d`（`docs: Record Run173 artifact closeout`。Run174 [`49104383680`](https://github.com/enjay-s/XDuckDB/actions/runs/49104383680) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `28m 24s`，Job 耗时为 `supply-chain` 19s、`test` 28m 21s、`native-compose` 19m 46s、`final-image-supply-chain` 19m 1s、`java-reference` 1m 26s，终态页 SHA256 `8d9eb657b23e0badd9f56ada60a1cb71ce862d8a91666f092563a9aeb186fe47`。final-image Artifact ID `16672348388`、ZIP SHA256 `2e93f08d2c75e0953bb23fa6dee433f54fd3d9b5258f15f335fbd0892d28ccd0`，image ID `sha256:36a6810d5d4cd01b6fac01e12b6f23bf0d0867dc785721bd8e6cd31e9b5139b4`，image tar SHA256 `b554d85e815665c4b4335deaaf31291cc1696e4a3297aa0710faec146db4b649`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16672506023`、ZIP SHA256 `1fb6a72167cfa1ef0ffc7a5cfac0d4f4db82673fd2f5a0c360759be844814a8c`，QueryId `20261213_113430_00005_tigns`；main/test ID `16673167407`、ZIP SHA256 `10a4365ff92af8133101220aa322ce07d6df974525a5232206e2312acb64eff6`；native-compose ID `16672757210`、ZIP SHA256 `0c17f34c904d55004b67bdcbf7224fe8fadd06b45211d56e5da3c10b1f9a8610`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN174_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run173 已闭合基线 / R671 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@5bd91626cc053fa98b97e801ee666ca77c58dd46`（`docs: Record Run172 artifact closeout`。Run173 [`49100089127`](https://github.com/enjay-s/XDuckDB/actions/runs/49100089127) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `40m 8s`，Job 耗时为 `supply-chain` 18s、`test` 40m 4s、`native-compose` 19m 33s、`final-image-supply-chain` 20m 32s、`java-reference` 1m 15s，终态页 SHA256 `134ba7d98a03152e40d2326f6e321f0f38db7b64fed41cbe5ec446f46194f1f1`。final-image Artifact ID `16670394169`、ZIP SHA256 `3bd7ae7f064c7c936f60f86cf53e605a45b70f1ba456cb584b0095a04821a62c`，image ID `sha256:180c16f6e46cf47475874a732b06d9ce018b176a34b8fb908349313ca8216745`，image tar SHA256 `64b4764620c91df4b5342cc6f600ebe12e1017c07416a7299179b3cd017b3f20`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16669864656`、ZIP SHA256 `1f2e99265af98e50e0928de9be1a3144b38952e5b6cf81b307054d3bad8fdf31`，QueryId `20261213_104800_00007_e4fkk`；main/test ID `16672056604`、ZIP SHA256 `f3c5615461e648985a4b709726fe2bf6fb7f27c5745f58217f27d96642e37f26`；native-compose ID `16671151824`、ZIP SHA256 `2d86b5fc1ba160f90ceced75f0443513a302b1727c4a2d4a270326accb022ffa`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN173_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run172 已闭合基线 / R670 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b67c6e899a87510ede8c38c0efe69448b1b8954d`（`docs: Record Run170 artifact closeout`。Run172 [`49096401594`](https://github.com/enjay-s/XDuckDB/actions/runs/49096401594) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `32m 59s`，Job 耗时为 `supply-chain` 11s、`test` 32m 56s、`native-compose` 23m 17s、`final-image-supply-chain` 25m 3s、`java-reference` 1m 15s，终态页 SHA256 `2319d5e7ce9c4e3153e20a298988ccf831ddb1b9cfa42c1a6990ae344e16facd`。final-image Artifact ID `16669299919`、ZIP SHA256 `71facffe0fc724b7345e1cf0c9f5e17019afc999817f29d513d0f6c76df54f98`，image ID `sha256:1c1b851f733fc2403fcd075531523a5f4fc16f27c4588539c3e7f0b67590a7d8`，image tar SHA256 `d3a59d2ea9a58c2d8f311555598ee0458e4c7ac05be160082bdacd608a888cf2`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16668687812`、ZIP SHA256 `14c85f14e2b10579e3e872b055d132a29df372a5c2749ceb6740a3cffe09735a`，QueryId `20261213_100810_00005_jqut7`；main/test ID `16669603214`、ZIP SHA256 `7a32ce4a96bb0f226981dd644a30cd0e6fa127dc691afcd3016be8811e6ba03c`；native-compose ID `16669378964`、ZIP SHA256 `86a2db29fbf6eb694081c556dbd3ac053838749ec0c1350d7453e85431aaf85e`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN172_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run171 已闭合基线 / R670 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@08ad5e1922c7b5caa7d80b8b5a1c4a80666895b3`（`docs: Clarify ScanTask projection contract`。Run171 [`49095852050`](https://github.com/enjay-s/XDuckDB/actions/runs/49095852050) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `26m 43s`，Job 耗时为 `supply-chain` 17s、`test` 26m 39s、`native-compose` 23m 5s、`final-image-supply-chain` 21m 10s、`java-reference` 1m 22s，终态页 SHA256 `f2887d3f3fd7f399d86f8deed465ea563f6ae786b6da8cbb773f56ee75b8f012`。final-image Artifact ID `16669113747`、ZIP SHA256 `17b1c431cff26e30d140a81eaedf57a15743e90dd7d8f622e3cfd4a466a45812`，image ID `sha256:d46c276bb1ee89ff45b130bb84004e80034f2312128ab819969bb2e5c34d91cb`，image tar SHA256 `29ff61472335e7b28fbe73aaf936d441fa743d91174c3f0e7c4443ff73cdf6cd`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package。reference ID `16668865488`、ZIP SHA256 `fc529b8cbd875f5cf2f13549e08c5b87c524823bb446645c60d196470287399f`，QueryId `20261213_100227_00005_pk8t4`；main/test ID `16669482846`、ZIP SHA256 `42ee12b3063b68b334e2bb2fc2ed1a48ba9b4f580e4fc84ebc54fa9a978fb928`；native-compose ID `16668554937`、ZIP SHA256 `7b0977c6e458dbe8606158913512f3529a5510c7489b03d83d0af0c8b8919caf`。复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN171_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run170 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@385bfbbd1994923f22aa5085e2d1c450997f65bb`（`docs: Record Run169 artifact closeout`。Run170 [`49092685860`](https://github.com/enjay-s/XDuckDB/actions/runs/49092685860) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `28m 14s`，Job 耗时为 `supply-chain` 17s、`test` 28m 10s、`native-compose` 19m 23s、`final-image-supply-chain` 18m 54s、`java-reference` 1m 18s，终态页 SHA256 `641b27e595ee532c7e11fd0d957f5cc134ace9f8c682cc6030445bc725f7f61e`。final-image Artifact ID `16667284368`、ZIP SHA256 `48828038adcff868562c67bc37f962aa572f2d018ec8a262c369a1839282a4a3`，image ID `sha256:532c2e8f997520c6d5983d4a3561ccd94645e77495c3794f14bd0aff763db6fc`，image tar SHA256 `7a3a8786348fd44ccd10bed06163bc991941f206069743319b1cf279803083d5`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16666873738`、ZIP SHA256 `b12aaf6efb9075870ea3e2e98082c58a303b57621d515c78a57d39ff2efe6cb7`，QueryId `20261213_092817_00005_c5jtp`；main/test ID `16668013415`、ZIP SHA256 `915f797e24d486c548df73798297c69a8c24dd49049383fd39fb0f78e4cafa10`；native-compose ID `16668161329`、ZIP SHA256 `3c1bf10d5dfddc758c81b44f6b6887e757ccdb76b87487b5dc3d708f93d118886`。R669 复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN170_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run169 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@195e5d0b0680d4efe2ed0f3c9b901afe850682b9`（`docs: Record Run168 artifact closeout`。Run169 [`49088492585`](https://github.com/enjay-s/XDuckDB/actions/runs/49088492585) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `38m 40s`，Job 耗时为 `supply-chain` 18s、`test` 38m 37s、`native-compose` 22m 24s、`final-image-supply-chain` 23m 57s、`java-reference` 1m 15s，终态页 SHA256 `37d6a8063324c123905347d68deeb7e74c751f99edd52e03644d30c287845851`。final-image Artifact ID `16666292720`、ZIP SHA256 `89c11adff26fd8f094c439d4f424a00f4517a50602841e57e0ce30f444fd9815`，image ID `sha256:08162163895a631cf8491261e05b363f1675fb3d3e44c39cb8a7bade6f090af2`，image tar SHA256 `0287d1d175aa95683c8a2b166b7abe546190a8ea8a8c5b2c22d65fd02f5db454`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`、Grype `0.97.1`。reference ID `16664814933`、ZIP SHA256 `c3c6a4bcc2f232c0c1d85166bb227b5d13b8e5ed57cac0236e7fe8eb192edbe2`，QueryId `20261213_084316_00005_jwx6v`；main/test ID `16666921755`、ZIP SHA256 `32d8258e174f0564d5c75edae7f02fd6b6055ea6919105ea13994aaed2e441c4`；native-compose ID `16665982699`、ZIP SHA256 `d67fd0f39fe16c1d927c7ad2cdecca6415159f86fe07677e7c85f4a0bc4a29b0`。R669 复算 `ERROR_COUNT=0`，tiny/SF1 TPC-H 各 `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC 39 组与 S3 40 组行多重集 `0` mismatch，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN169_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run168 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@7939ffa334c69c82274e6d1af6ff6c75a5a96a9c`（`docs: Record Run167 artifact closeout`。Run168 [`49084682050`](https://github.com/enjay-s/XDuckDB/actions/runs/49084682050) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `36m 29s`，终态页 SHA256 `7b61491a549b40d5f7d46d466f40ea220f86cd93cbe549118c8f964042345fad`。final-image Artifact ID `16664127480`、ZIP SHA256 `ba3264b68f498f5339b0614606d82dbd10cdd5cd45b0c1bbca07f6dc5b0c1837`，image ID `sha256:d930ce4aea385a6b25b128f4a019926b94705b2ad9f15f853b0a3f342a3d4352`，image tar SHA256 `ae7fd8435d292fb47969e3a518d19e9561d755c17cc1fbea62a28b06b01b0ece`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16663369078`、ZIP SHA256 `cde73807df17a4ca1301114306f0334d533b05686e5c045cb192c92fdf6b6c05`，QueryId `20261213_080119_00007_zd48e`；main/test ID `16665052156`、ZIP SHA256 `6913e1ffa624522cd45e7bd93a1aa2380517705427eaa500a49b74a56fa19d42`；native-compose ID `16664289352`、ZIP SHA256 `7a92d3d01761c0c405d922a2f14a541a50bba3ebf584ed187564fe6d7a859301`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN168_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run167 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@f0aa66437c46c77ca6f1cbc4bdec0a7ac0d9625a`（`docs: Record Run166 artifact closeout`。Run167 [`49081725788`](https://github.com/enjay-s/XDuckDB/actions/runs/49081725788) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `27m 11s`，终态页 SHA256 `0157093b9ec44bb5850fd3ab1c640e59551898abdf7d82f6543e9bc8497b7ad7`。final-image Artifact ID `16662239711`、ZIP SHA256 `acff0efd4d47bf334db2da8590eeda0a9f54cc5009368583e616ebe4f7d17aa3`，image ID `sha256:04a01f63e8ce00631ab1c3da0dade122d6d5219bf61ac7e8d37b2903563a0492`，image tar SHA256 `c5289328f34a19262276af2ae8b6fec1f03341e0e3cdb46a8b522c345b3218d4`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16662627501`、ZIP SHA256 `6c2af7c08e4c904d257f3b8b48156570677094bf45ec402322e231092424f00a`，QueryId `20261213_072649_00005_5n34h`；main/test ID `16663302973`、ZIP SHA256 `bcfc078f6477e420fc0b9f94dcb05d552137fa9253ba3d8d1f289cc9229fa32d`；native-compose ID `16662887843`、ZIP SHA256 `8f18095b69a848ddb90d8eb2ca2dfa043e923e652c8426132ae594afee3d6800`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN167_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run166 相邻闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@0af2837ea9afdc1915df2da769535aeaf7485cf8`（`docs: Record Run165 artifact closeout`。Run166 [`49078802327`](https://github.com/enjay-s/XDuckDB/actions/runs/49078802327) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `27m 48s`，终态页 SHA256 `dd4088fea7630abb4682567ab79bcde4742ef02625d166cc92502326cce99ac5`。final-image Artifact ID `16660959294`、ZIP SHA256 `aba97ee13e4921569de6f795a6531949daecbbe49565a2fb8f49291a0e117593`，image ID `sha256:51ca54bb1dffe7df0abc7effe38299f9a54fe8e4c759f3aeead9d5e1b59daf0c`，image tar SHA256 `e85360528ef3efd9c69d8a9caaaf290c060ab79dc662d630d7b581fb27f22a2c`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16661577016`、ZIP SHA256 `c4b5b355aab4bcd45ce38590392a75055d1472090cdea0163fff6ab5290dfacf`，QueryId `20261213_065301_00005_kbw96`；main/test ID `16662760748`、ZIP SHA256 `97abed64e12434315d8c9f38377cb0f4dd44db2dd442917e567167100c87d4a6`；native-compose ID `16662281259`、ZIP SHA256 `0926338498943972f60fd999f71bb2c74d93b7fb5007bfc327018d0a85d3c133`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN166_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run165 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@5169ec30cf0aa127aab47144b55ac80bb44208f5`（`docs: Record Run164 artifact closeout`。Run165 [`49075926077`](https://github.com/enjay-s/XDuckDB/actions/runs/49075926077) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `27m 26s`，终态页 SHA256 `f7ed9beaceddb2c5d5bb11d25b1f3f18f4d171f2f716a02af1d1cff9775e29b7`。final-image Artifact ID `16661100690`、ZIP SHA256 `cba223d1df3040a54b697968b95f6a0ff5bebac12f9c16a1dd830121e7d9a45e`，image ID `sha256:ca54335581dc6edda130004138d631a4087ad42e91acb389e1a874054ed83eb6`，image tar SHA256 `a06042b3d99959a154dfe4346b71157ee897fd016a35d9c403ac31aaf6187b8c`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16660525999`、ZIP SHA256 `9587556b4a6177199eb5f4148f26503f6810df324eb32393b6678bf92e750927`，QueryId `20261213_061914_00005_cm3g5`；main/test ID `16660986270`、ZIP SHA256 `5777321bd5321c6b250f42338a74733a542d26a2e5c78e0c4d47c2f7c602c3b7`；native-compose ID `16660632543`、ZIP SHA256 `a1ae16361c73d1d948c7edbc7aca4aab1f4da535321ac2a8894c9bb43c08608e`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN165_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run164 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@3ec7c036f7d82bcd6b64ddea4226a341925f2b57`（`docs: Record Run163 artifact closeout`。Run164 [`49072077791`](https://github.com/enjay-s/XDuckDB/actions/runs/49072077791) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `37m 7s`，终态页 SHA256 `5afaff1bc8174c0864cb3ddbb3557a097bb8b75ab38dd42b81000e541b9d30eb`。final-image Artifact ID `16659272028`、ZIP SHA256 `dc9c551edf472c86ddbf8846568e7e319be4911600948170da8e2bc4c8ba5bfb`，image ID `sha256:fb5c56cc58deb1b5c6410e345da5d9ee319679d8271e2631fe9259f15ee99142`，image tar SHA256 `412bc8318d89aa0db2fb992e8fcefb001c00d1a59354c214fa235c32dacecd1b`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16657624167`、ZIP SHA256 `9fbaa1efd8fd569da50287f419dc5a1fd5b26b085f03abde972af33fc352e3f7`，QueryId `20261213_053305_00005_dspyx`；main/test ID `16659289419`、ZIP SHA256 `0719d71d0ad46b988aaa13246055d59331aaa67813d8ca7967ec85d42cd7b6be`；native-compose ID `16658639263`、ZIP SHA256 `5ae00dd3e77ed5dfc001d7043166aa8e75b60444d4824ec8e71d9231d822cc1b`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN164_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run163 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@90aefb9b067ad02acf9f67d8e1a47525434e963f`（`docs: Record Run162 artifact closeout`。Run163 [`49068281737`](https://github.com/enjay-s/XDuckDB/actions/runs/49068281737) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `36m22s`，终态页 SHA256 `1400cca31c93c75cfde28ba348bc95bfd2e5ec520db8c658264f13a29e2a7852`。final-image Artifact ID `16657179683`、ZIP SHA256 `146782e4867686c5c05538df0d50da190b505cc757494b784900084967ec42ea`，image ID `sha256:5898d4a6e6854b277495832b4e2916d839c347ea19d3a245dfede8348d597f3a`，image tar SHA256 `bc7edfa1c25b110d9d9016496b3f0bbceeeb0b15b181f73bc35e619717ca0310`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16656019598`、ZIP SHA256 `387685e982a4233c21d9d20fd927cd4b0c52ac5ad130fe1edd0eaf66fe90d509`，QueryId `20261213_044750_00007_e9h9s`；main/test ID `16658177598`、ZIP SHA256 `edf8c2c787719eabf6fec392700bf3c318d91e64f8692a4130fc3277f50e0cfc`；native-compose ID `16658150137`、ZIP SHA256 `ecda77dffb2464eb92de40e9dcaa5ce50e57a479d219155dfe3437c18fff0b58`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN163_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run162 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@f674f9d609c4314e18bed10f49b015e113e35e22`（`docs: Clarify Run159 adjacent baseline`。Run162 [`49065147645`](https://github.com/enjay-s/XDuckDB/actions/runs/49065147645) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `29m14s`，终态页 SHA256 `25eb4dff17ee1c079ab1dc20352ac44ad951d8a160eef4ba06b62c1e9d6b2a0c`。final-image Artifact ID `16655973929`、ZIP SHA256 `6739168163e58edc114166736bdbf7f1fbaecc335536271a9b5428e406d06971`，image ID `sha256:16fc1a4540009be4ac3280e322626af3a7dc1f072cde529d6282b8cbee368a25`，image tar SHA256 `25ef968f134155aa4a81f8b43369e8f4bf27971e1541f7359922a3fb8f2287fe`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16655910451`、ZIP SHA256 `96a6658d8b8d377e8248ed22840de5e230cf843b8a6b833dd52343e60216a9a5`，QueryId `20261213_041026_00007_wda5w`；main/test ID `16656313964`、ZIP SHA256 `1882e162e8db9bfde1e44d363180733ade78998d6864993afa21250d83611f9b`；native-compose ID `16656500708`、ZIP SHA256 `0dd34709e51d03d42e1c796da42ffe298140dc016222b2b182f46f99ac295742`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN162_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run161 已闭合基线 / R669 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@4de6dbe8fa5c0921054484e057320db4671f860e`（`docs: Record Run160 artifact closeout`。Run161 [`49063573250`](https://github.com/enjay-s/XDuckDB/actions/runs/49063573250) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `36m35s`，终态页 SHA256 `a1a36dae636fe821a3e8361c1c434b25fa6a3f336d952f4818429a5274af2838`。final-image Artifact ID `16655088701`、ZIP SHA256 `be208b32628a98d480919cbb4920639d5efbf43c84097e8e5469059479d8044b`，image ID `sha256:9f70ccc2f9512b323ea73059762a154ee55611a091443b9b33c401f02747b9ad`，image tar SHA256 `7e8ea109685bdea85889f0525e2f262d29bbd30f8aef5f011f07e5a922ffc7e8`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16654274910`、ZIP SHA256 `90105b98f5ba3ced61fcc928b11b781d4e69d8a46bb8d166791c64d91b451529`，QueryId `20261213_035150_00005_arfwh`；main/test ID `16656212686`、ZIP SHA256 `c0da020791ad7cbcd39c899cebcc12cec1de1025979b5b1491096df62f8edc93`；native-compose ID `16655193821`、ZIP SHA256 `d122597960fd5dda73fb3811413d2b62c0f1f475713a0492b3216e8bce6855ad`；R669 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN161_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run160 已闭合基线 / R668 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@82f1ce95786c3361b21f67da5112bb8f325366b8`（`docs: Record Run159 artifact closeout`。Run160 [`49060411785`](https://github.com/enjay-s/XDuckDB/actions/runs/49060411785) 公开 HTML 终态五个 Job 全部成功，Run 页面总时长 `28m15s`，终态页 SHA256 `327289f2297734a3303942c1ffaac3ab93c7ff01321f505f3bb9376f6a0bcb9f`。final-image Artifact ID `16654232512`、ZIP SHA256 `1a9a75625106920be4c5c7a75d6fbcad584996055b5ebb0aabb43e01733064d9`，image ID `sha256:cbe65adc5561a5ff9811b497eeba60d9bcbc869106182fc4f11ab87e171cf88e`，image tar SHA256 `bb0a051e0ad2b1ec7bcd93558fbd3c22255b0e67b3e3d93d4692fb3565546859`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16654085071`、ZIP SHA256 `9617fef807fa6ec8dae841613b9b74eea00e2f54593e85cda3bc21c89db9aac3`，QueryId `20261213_031444_00005_mztyv`；main/test ID `16654407266`、ZIP SHA256 `5e6f2f96247e8b7ffcf68d1c95a4326b81f5a9e22c3ad6f1e72cbb5ef88e4cbe`；native-compose ID `16654298152`、ZIP SHA256 `0654fdd9832212b4e9c838c8ab2f24a0fc6d3cd0182dd94fdcd0085662da3441`；R668 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN160_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run159 已闭合基线 / R667 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@bfc14e77c29b6dd0afcefb4a9e288dd6458fc869`（`docs: Record Run158 artifact closeout`。Run159 [`49056565142`](https://github.com/enjay-s/XDuckDB/actions/runs/49056565142) 公开 HTML 终态五个 Job 全部成功，Run 墙钟 `30m52s`，终态页 SHA256 `1aeb147a2c29bb94c9c92fa3d685a4e374d649e24745556b77030c48230c4b3f`，live readback SHA256 `9e4f5e1974ddbf7216877e6e04067af08dd537824eee1c596450e2e5b57da94b`。final-image Artifact ID `16651459861`、ZIP SHA256 `52d8ca1b28b02a103e36b49fbda4de3347eaaca66865c0a5667acdf3aefdc8f3`，image ID `sha256:5d68c1729bea46d7f7a49852e648759bc56c5e89a0d33ccaa3e34ec3de74ce3d`，image tar SHA256 `37ba7d70f7374bffaf3d8ee5da144f8a270833d53e6a28a4627cb385728c28d0`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16652320221`、ZIP SHA256 `cd2d3a28dea64b4eb0a549611452dbac4527162175d03fa83518be46dfdeefd2`，QueryId `20261213_023024_00005_94tdj`；main/test ID `16652194442`、ZIP SHA256 `442efdf9f217e7fdb43e0675dae222d58c2b8c4975848406b12daa508f5ffe97`；native-compose ID `16652224375`、ZIP SHA256 `98915518d2a8b77700336a6ec724350c4a9149c131994ce3da966393457ecac5`；R667 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN159_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run158 已闭合基线 / R666 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@9fbaf297bc5f58e96e2ea6dad75631c6dd12b57e`（`Fix Run157 q21 partitioned unique-id join binding`。Run158 [`49052057994`](https://github.com/enjay-s/XDuckDB/actions/runs/49052057994) 公开 HTML 终态五个 Job 全部成功，Run 墙钟 `30m44s`，终态页 SHA256 `e48b3efa4837f6a28bf94cbd3e38bfc5d2efef5ad9079ef8f434311781f0e23a`。final-image Artifact ID `16650234665`、ZIP SHA256 `31f86d93b21a130c9568150afaf56a3619073de71d35c5e4c4ef310094ebde4d`，image ID `sha256:306ccc15905af254d9bea282302d574aae922700567a8060ad8c60e47a9f57bc`，image tar SHA256 `c937c330b7fbdf53e71dbeeec1355c71a096d65362f18a78d716900e88713f97`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16649926310`、ZIP SHA256 `422315941ff5f999f0c0fcccb56ca288248ec245a10ef416077bb330d1d3a0cc`，QueryId `20261213_013833_00005_acnx6`；main/test ID `16650503909`、ZIP SHA256 `176dc36ba377dbdcb789f1404a75f5dca437f8bfefab2ea5463d84735cf8c8de`；native-compose ID `16650278537`、ZIP SHA256 `795c6551aca0e58b2897babc5b03c833fe52e4f5bc6f424517f331e775673dc3`；R666 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN158_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run155 已闭合基线 / R662 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@e983a7f9bb6b41347251e325d0513f891fa187a6`（`docs: Record Run154 artifact closeout`。Run155 [`49032788355`](https://github.com/enjay-s/XDuckDB/actions/runs/49032788355) 公开 HTML 终态五个 Job 全部成功，总时长 `28m44s`，`test` `28m41s`，终态页 SHA256 `c12086239614c21f005b3034f08d2519903fb7af0ad6a57a15afb9d21d27eda4`。final-image Artifact ID `16642700738`、ZIP SHA256 `f558a8c4c7497d48b4e5cbbd36aa9a2316f9986ee0faf872c9f08ab4394937e6`，image ID `sha256:6ba6b0dad00d064ea5e5ed001b87b94ee902d85d3e11d152af2fe2a4a61605c1`，image tar SHA256 `7cbd860527655503739c7b839cca2fffd130785ddc116e41dab4a40dc031e7ee`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16642170377`、ZIP SHA256 `dea8947e3412b749ff33322faa8b3eae325d0928b16500d947a7ad0243c99f22`，QueryId `20261212_221239_00005_e5a78`；main/test ID `16642767095`、ZIP SHA256 `29814fe80a712e056b9a52b6714ef65d43433f04f820ceaa2c1893dba22ce0f3`；native-compose ID `16643300728`、ZIP SHA256 `1049a76c9817644b1fce935e9572835676c5d460b1931f135cbda047a78071a0`；R662 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN155_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run154 已闭合基线 / R661 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@28099bdc93a2456cbeb98edfb2e28bcf486834bf`（`docs: Record Run153 artifact closeout`。Run154 [`49028285045`](https://github.com/enjay-s/XDuckDB/actions/runs/49028285045) 公开 HTML 终态五个 Job 全部成功，创建于 2026-12-13 05:26:14 CST，总时长 `39m41s`，`test` `39m37s`，终态页 SHA256 `ea32bb266ccce83dd7cfe3781c9aedb6ec8ac593370181b4538fccc6def414b2`。final-image Artifact ID `16641240015`、ZIP SHA256 `577169960817e4a9d0d7afa59ec385d759eef6e5d0aca519e23a6007ae4c6fbc`，image ID `sha256:9d5cdf79f43bc699e8ac72bbf1c01c941a8d4c00c4137c5b6a46edcbd7bfb1e0`，image tar SHA256 `4d6ea4e9f2c1f9044fd31721f503409ddb001125fa7c7536971bf2958a533c09`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16640061132`、ZIP SHA256 `48bfb245b1ac74beb20ab1a9d4a4fd975a95c256de46819c9c22ad2ead29db1b`，QueryId `20261212_212723_00005_qqqxm`；main/test ID `16640329769`、ZIP SHA256 `593e3ad8cf60f806553f42159a238583bc1e5d93992f6ae361b97e72a632dac3`；native-compose ID `16640636882`、ZIP SHA256 `91fb3904a0249552a6483eae138d3573677470947344dd61c68d3d86c8272d95`；R661 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN154_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run152 已闭合基线 / R658 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@75e5bdece6d9812c6d036a291810383e7999806f`（`docs: Record Run151 artifact closeout`。Run152 [`49020627674`](https://github.com/enjay-s/XDuckDB/actions/runs/49020627674) 公开 HTML 终态五个 Job 全部成功，创建于 2026-12-13 04:10:43 CST，总时长 `36m5s`，`test` `36m1s`，终态页 SHA256 `a70b585a6ee03ef284b081bb4ee4ea9e03926de853dfeb1b4d198e0f002d81c0`。final-image Artifact ID `16636643908`、ZIP SHA256 `870d7f84e259a7dc19fbfd8fde9a54084c7dfabd3f9bb323fb3861615d0827df`，image ID `sha256:e4720a60a01dcd596cc4980f87736e9322465202b410c9b70537d2e0e9ac42ee`，image tar SHA256 `3d624db8152eaae45f2cf9f201e82ff1605c1b6240bdc9b768e3416937788afb`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16636970351`、ZIP SHA256 `56af8d8e718a3cd973116cf55deaed2a6eb5133052ed27f763ad476196df5ff3`，QueryId `20261212_201155_00005_dm2cc`；main/test ID `16637333750`、ZIP SHA256 `d8674630aa219cdafb653aa68dd89249d11c20b384fa3ea4afe952cd7b4808ce`；native-compose ID `16637502251`、ZIP SHA256 `6f90c35905592e62af9e4d7c6f11d0809eb08c23e96b162f011c86b5af15f465`；R658 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN152_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run151 已闭合基线 / R657 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@a9b6820314119f8f998b5d4aa447b9d2341b021f`（`docs: Record Run150 artifact closeout`。Run151 [`49016458860`](https://github.com/enjay-s/XDuckDB/actions/runs/49016458860) 公开 HTML 终态五个 Job 全部成功，创建于 2026-12-13 03:29:57 CST，总时长 `31m11s`，`test` `31m8s`，终态页 SHA256 `7f1ce00a2c2d13398066a9e5b0d6a0a8e02dcb8036bc3d2fcbd04a781e747ef0`。final-image Artifact ID `16635656724`、ZIP SHA256 `163ae49b819a4010d2435bd6945798bed5cda92f240f8278b8b8724584a74e0b`，image ID `sha256:bb49944fbb64f697f33cdb2d8ab0373f2c50ff384b7feb0e2ee38519b3c25aca`，image tar SHA256 `bd7b4f5c8503e5d468b4954973f72321567e008cf2b505de0e5df3b72b37475b`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16634587173`、ZIP SHA256 `a6ecc7ac392023f38b467baba4c2e4359a905cfe45792a8cce59f9c9afc77756`，QueryId `20261212_193112_00005_nftgh`；main/test ID `16635638702`、ZIP SHA256 `45cdfb65e76850c5bf96985eaa3c11271be80ac8208a8f1f04b4dc4246694179`；native-compose ID `16635682949`、ZIP SHA256 `6e2dcf17d1870ec4477779c81a0681335861059e72fee952ecfbffcdc97e1519`；R657 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN151_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run150 已闭合基线 / R656 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@5e1dfe5e980f0238c6f80d2937270339dca3c91d`（`docs: Record Run149 artifact closeout`。Run150 [`49011717678`](https://github.com/enjay-s/XDuckDB/actions/runs/49011717678) 公开 HTML 终态五个 Job 全部成功，总时长 `36m9s`，`test` `36m6s`，终态页 SHA256 `339b956addf2f1ccf2cf1e4d0e71d748779d8860ebf5445c40aa4b8916c8ac8a`。final-image Artifact ID `16633028508`、ZIP SHA256 `ff907baa42452dd3833a3cb7e3fa78ba769dd461be300e2ebf84b5955ef54b36`，image ID `sha256:7dea0e372c9c8ff5b55bf4c1f1ce5e5b907913b6aa631d0a4980b6f7adc09397`，image tar SHA256 `1d222b2a77513c094425521fd2a7f74a88589e5f4ff88379e9c496e1e44397e6`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16632796740`、ZIP SHA256 `1064fcd78987302839881013c3591282c353d03811529e3c56704f579d6d8d1a`，QueryId `20261212_184447_00005_h62c6`；main/test ID `16634047449`、ZIP SHA256 `26da42b02c7068e190ac424e5d8fb9dd95f346b05191ec0ae3fd506ca610d250`；native-compose ID `16633103987`、ZIP SHA256 `56794baee92e0d672f96a5b08925c81893434b8d4d77fd27aa54504c8852e3aa`；R656 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN150_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run149 已闭合基线 / R652/R655 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@3ed7a46b0033fe1f3ac3c43f647bf6f190834214`（`Pin GitHub Actions to commit SHAs`。Run149 [`49007647920`](https://github.com/enjay-s/XDuckDB/actions/runs/49007647920) 公开 HTML 终态五个 Job 全部成功，`test` 29m10s，终态页 SHA256 `4663d6e2dbc0afb625b6f2ece76ec87088a971b0945b5d6021120946436f3cf6`。final-image Artifact ID `16631682938`、ZIP SHA256 `2d2c810b752979dd5aac2e135ac2be31b6c93ed3ebb7c955895d6575115f267b`，image ID `sha256:d780423e1ae9f7cf71fe7825e860531735a4e0042363a678ad1f1cce85584ed4`，image tar SHA256 `1e9b35d6f5aa90a5c120023ba16ddca1a5c3761ca7dfb6c24889f0c4d25f8b64`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2402 files、2915 relationships、84 个 `NOASSERTION` license package，Syft `1.54.0`。reference ID `16631385360`、ZIP SHA256 `91e9d9a7dd93c9847f81408896fe2bcea7a8c6f328b24a38c909733e51c6772b`，QueryId `20261212_180539_00005_7xk35`；main/test ID `16631548722`、ZIP SHA256 `b8cb62357a42dc61d123ac25beed0176caece966a6f424dd1f743fe303c1385d`；native-compose ID `16632007030`、ZIP SHA256 `85788b00a28f19326f4b1f3b5907b36b5c7c6127385da1ed475df0d64ce3b9b7`；R652 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。R655 仅修正 `run_number` 模板标签。状态为 `PASS_LIMITED_SCOPE_RUN149_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run148 已闭合基线 / R650 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@1679e04ba2714cc4428fe988441ff40227891b9d`（`Document core execution helper contracts`。Run148 [`49004515472`](https://github.com/enjay-s/XDuckDB/actions/runs/49004515472) 公开 HTML 终态五个 Job 全部成功，`test` 30m21s，终态页 SHA256 `e8aa5fdb0d604c94bae39f789435848af0eff4853f787f7c0af7b5d3ee2fd6d6`。final-image Artifact ID `16630766450`、ZIP SHA256 `bdc2bfcd35f7a4bb77aa7547ef64f092d064436c5e28a7cd6bd1c314c60bc5a6`，image ID `sha256:23a02dfbc5844437248e951952d63612c39824968789a58336d9babb9c84cd72`，image tar SHA256 `b89f6797c41588b5fe03fb9f3ea79c8945aab1f56d64be532e941730a16bd628`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16629154021`、ZIP SHA256 `22606a969deb93911fa11f23493e2fdf2fbd904192927110937b3cbe760afb56`，QueryId `20261212_173503_00005_89smd`；main/test ID `16630513036`、ZIP SHA256 `b8fa484ed094f5168552dd737dba31796ba0414aa83ac4b52ca824cf304fa718`；native-compose ID `16631025159`、ZIP SHA256 `2c0471a39c7769a6274aa37863bfc8c8809d84c5241703cae5f42f21eabe548e`；R650 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN148_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run147 相邻闭合基线 / R649 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@788f83aeeb42988d715676685c6f66443dbf5480`（`Document Run146 artifact closeout`。Run147 [`49003888600`](https://github.com/enjay-s/XDuckDB/actions/runs/49003888600) 公开 HTML 终态五个 Job 全部成功，`test` 28m29s，终态页 SHA256 `4ef20e897dca8c3d955c857d2fd4fdcf7c2bf35aca173e54a699edd96614e113`。final-image Artifact ID `16630072229`、ZIP SHA256 `81fbd2d159b4b8bcd042e62a7ad5d65380f1e6579bc84381364ea132c76d6649`，image ID `sha256:4cd39f726094175023f4ffca00e5fac7bc01cee3a4ad35f0a8558bd0dbcace3b`，image tar SHA256 `d906128d5b726bdd6f0a8b84baea0782214fca356d13848849390a90b320ac05`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16629422885`、ZIP SHA256 `9c9086dbce51f95bc31f31d130420b18f3b78b3dc3d1476e221be7eeed502f08`，QueryId `20261212_172905_00005_rp332`；main/test ID `16630951095`、ZIP SHA256 `7f7174019647fe044b52dd8a1ba2727faf3e60af9545027e81fe4517ff227bbb`；native-compose ID `16630550657`、ZIP SHA256 `3562cb8418a8c6f29d3e0cc70bb49308fbce30a852e5b0bedb9d689ef50d57f2`；R649 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN147_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run146 已闭合基线 / R648 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@8558c6cc36464329a5a1facaefde55e1c49b6153`（`Document Run145 artifact closeout`。Run146 [`48998970808`](https://github.com/enjay-s/XDuckDB/actions/runs/48998970808) 公开 HTML 终态五个 Job 全部成功，`test` 38m23s，冻结页 SHA256 `3efdb4b5ee5a096798645f8b8cb64149601769f7ae21077ce710f51137e3687b`。final-image Artifact ID `16628440502`、ZIP SHA256 `d9fb83925a73fa49e6c776c7b7bdb97320e8d925aead002c71a295072fbaa381`，image ID `sha256:f1f467ad3efe053957bc1be46e1351d03c2ec626b02b54c5b10ea81e64a70109`，Artifact 内 image tar identity/file SHA256 均为 `64d46dec901cc1ac6ba600984021002fd413e3266f3ef7838c3d772933eb1640` 且复算一致，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16627068676`、ZIP SHA256 `44527b319a1e71afadb54d384d9af39ca57ca54161b0c62f7eca00fa3e3b0a25`，QueryId `20261212_164136_00005_u7xis`；main/test ID `16628723000`、ZIP SHA256 `bd0c57b91897a4396aad757609568b86cd35ffd980386e238a504042a4705943`；native-compose ID `16628596258`、ZIP SHA256 `7be03f02d59aa97186e2c0c72b11d1ad79335ca148cf3e311cdf93ef643f8729`；R648 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN146_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run145 已闭合基线 / R647 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@1b4bd687b1ef30c61d87a0fb47739db83c019f9c`（`Document Run144 artifact closeout`。Run145 [`48995234854`](https://github.com/enjay-s/XDuckDB/actions/runs/48995234854) 公开 HTML 终态五个 Job 全部成功，`test` 27m55s，冻结页 SHA256 `e4afffd6d92c4b299038ca3a74cc6aef1e58932e01321ee473936eda075d6bb9`。final-image Artifact ID `16626695752`、ZIP SHA256 `adf7053c94fa120b69f8d9fa40494c8a1f0dba09358262cb4ec515a34ff8bfe3`，image ID `sha256:63732eb1baabe39430405276b40aa8625354addccd3d5ead107fabe9daa779c2`，image tar SHA256 `94ccd5cdc0cfc0338b53e21a4a13719cb9805fbbd3f56dff70141980e20d432a`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`、`not-fixed=52`、`wont-fix=17`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16625113702`、ZIP SHA256 `9c2ff073fb3dde18efe8e8a9b6218fe8951ce4f66b64f35a0b92c361c674dfac`，QueryId `20261212_160528_00005_f6umh`；main/test ID `16625958838`、ZIP SHA256 `e262526047731432b5942e66993c382d9cb4f71d72192a80cbc72a631cbdd8ca`；native-compose ID `16626776465`、ZIP SHA256 `0d376bcdb6f0e2eef63710fe231bd019aaebdc4d3ef34652b3af5292736dc064`；R647 复算 `ERROR_COUNT=0`，44 个文本文件脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN145_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run144 已闭合基线 / R646 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@196292e6184c39958b90dd2611e264ff2a99dcf3`（`Document Run143 artifact closeout`。Run144 [`48990591797`](https://github.com/enjay-s/XDuckDB/actions/runs/48990591797) 公开 HTML 终态五个 Job 全部成功，`test` 37m56s，冻结页 SHA256 `98f9a78e4bcfe0c1a5a498b20fbba997f148327c872c751439dbc5c9d6b129c7`。final-image Artifact ID `16623529682`、ZIP SHA256 `31ae113e5b908811b308282bc8c7dbab2a678b33cc2c876e6f9dd3c54ef968c2`，image ID `sha256:4ef7ce187d7c198d6c265ab6ab296592cf93c46982476ee39e19acbd451c3596`，image tar SHA256 `47f988d1877fe7be3f74450326a47d12c6bae6cfae741a33ad0d15c97b6220db`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16623796679`、ZIP SHA256 `f0c3774dcfa5bf8ff1b618c98d57e3baae1ca90295458dc5107c98b17a7b6e79`，QueryId `20261212_151938_00005_4pjph`；main/test ID `16624783806`、ZIP SHA256 `d1b931d85dd4708c6d3ffe51cd435a7cde3fe2c80f5451b51b728a41a1505910`；native-compose ID `16624272936`、ZIP SHA256 `b99d83bdc697f70c9784590eb97fc33e1fd3ed5269065c5b82e45ef6d4fe524b`；R646 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN144_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run143 已闭合基线 / R645 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@438378f884dca60a31ce63deac1329f8cbd59ae3`（`Document Run142 artifact closeout`。Run143 [`48986924950`](https://github.com/enjay-s/XDuckDB/actions/runs/48986924950) 公开 HTML 终态五个 Job 全部成功，`test` 27m3s，冻结页 SHA256 `ff6224bd325d27e539a5066cf887b6769f4d6b9ebdcdc20abd75471d4ed7a67d`。final-image Artifact ID `16622383745`、ZIP SHA256 `94567260c072b43e4aaeec266dc4a0cc6035ff19a263cc75bb7f1ff45cd28bba`，image ID `sha256:4b5e630859ebb7d838ffac9127a1b799f5999b4771af7327b8ef3863a3442e59`，image tar SHA256 `44627822d3a07161a9d0f7d1e9581d4f03b3210fee1ca0ba72d9263d6a1e698a`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16621867510`、ZIP SHA256 `e218c8d0fb446cd5cd7385e1f53e96b14e8f9344f9c94ad3e478f2699d02fd96`，QueryId `20261212_144307_00005_crk8b`；main/test ID `16623171234`、ZIP SHA256 `f764230863c5ed4c42133dcbfb4bf12e1b092e5965b0eedb337f2a5eb60cc35a`；native-compose ID `16622896456`、ZIP SHA256 `46c84d55e43eb2e995d2b5ea004c3244c32d85609541199886200a80f64e8207`；R645 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN143_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run142 已闭合基线 / R644 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@4987d44d337c65c0b7ceaeb49f98718639385030`（`Document Run141 artifact closeout`。Run142 [`48983495165`](https://github.com/enjay-s/XDuckDB/actions/runs/48983495165) 公开 HTML 终态五个 Job 全部成功，`test` 26m24s，冻结页 SHA256 `4b0ca133b86ead25bfb7cc0ba8559be565b8227ec16277a27b3930d3f790cf07`。final-image Artifact ID `16621153263`、ZIP SHA256 `5d5dd3f4b6f149822418666b9f6151a761c371c4bc890119c1b9f0ebcf93be44`，image ID `sha256:e3591e09ad47c80c3bb21542aa900c77d2392e4953b31827e08410e07e5ca5c2`，image tar SHA256 `3c79033801dd73cdbd3bad773aa3ebe39787b7cbbd7b77d34bdc47eb9d78eaf6`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16620698231`、ZIP SHA256 `217f9b01d6b9d7f9b8395b488b3cc4ccb5993b9401825159232780fe7c81e159`，QueryId `20261212_140805_00005_iard2`；main/test ID `16620964284`、ZIP SHA256 `622ba64a85877d4c79aa8e63e42d84aaeeaa716c967d0df1efc50adbc3a63f47`；native-compose ID `16621890479`、ZIP SHA256 `cd580b73d1789ec04078285f0d7fb6970e4fa705cbde64a20e6fd5ec94b7cf70`；R644 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN142_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run141 已闭合基线 / R643 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@959bf8a7e7ecc8b1b046bbbe8c88b5038e149fff`（`Document Run140 artifact closeout`。Run141 [`48979159024`](https://github.com/enjay-s/XDuckDB/actions/runs/48979159024) 公开 HTML 终态五个 Job 全部成功，`test` 36m3s，冻结页 SHA256 `f5353d5db769c43f4ba98ebe235cf3a4cb71a84484ca9d1c278fb7e3c4e00cc6`。final-image Artifact ID `16619034470`、ZIP SHA256 `c3310582c78f074355343cbded9f69bade1bf23785e5fff89407518b46d852db`，image ID `sha256:250ed9b766b8a43805a762e52fe5e4cb6a07614c58d533ed3c18a095a6638b8d`，image tar SHA256 `085a13a4b06bd376fa0161405042631ea9f8e865825af3d0021220b51c91cd8b`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`；SPDX 95 packages、2400 files、2913 relationships、94 个 `NOASSERTION` license package。reference ID `16619315967`、ZIP SHA256 `893386a571631e6e88c3e3e3e8fec5134ccbaca555a4c5b78328f29dd5b0732e`，QueryId `20261212_132212_00005_7u2wz`；main/test ID `16620386235`、ZIP SHA256 `8e529b01bddb955ab2c5ac81c159c8e8ec44422fc4a22202a00ff4e095969e34`；native-compose ID `16619169627`、ZIP SHA256 `018fd40c45dbf984a5390b675e1ffcf48d0bfa356b7eb339a13f3e3c661c5a4d`；R643 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN141_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run140 已闭合基线 / R641 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@8c16c3463741b74bf82abbbfc5a10ad5ada55915`（`Document Run139 artifact closeout`。Run140 [`48975045916`](https://github.com/enjay-s/XDuckDB/actions/runs/48975045916) 公开 HTML 终态五个 Job 全部成功，`test` 35m41s，冻结页 SHA256 `dbd968c8daf76b5ff241b5f466c22d17d91ea3d7848690a9c139e256262b4577`。final-image Artifact ID `16617608439`、ZIP SHA256 `46cf834338f18782c390332aec4751ee722868ee50fb12362da8bc4da539fdd0`，image ID `sha256:304edf3cd60d4bee475a8d6c609291b8857899611de032c04c11cc9a5bce57d9`，image tar SHA256 `cd477ed465fa1386fd9a311dbbd0d85d7e2a3297afc2337b990f21475598bea1`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`。reference ID `16616574236`、ZIP SHA256 `d22882711c54d5af51d1438038f40a17b21c31d6c11b81617774e53f2e273f32`，QueryId `20261212_123822_00005_fp98r`；main/test ID `16618004783`、ZIP SHA256 `c2b3f3a6063c7f87b5a977c038a996ea8a1de444add786a3fcf3ca59474568ea`；native-compose ID `16618042823`、ZIP SHA256 `6b353395d56215b3c4776520d8ed8e707f92c4242a663ccf028bd22322f9a0c6`；R641 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN140_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run139 已闭合基线 / R639 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@98cd0971a0c7097c4361aa4ce0fcb3793c413a83`（`Enforce Python contract docstrings`。Run139 [`48970737869`](https://github.com/enjay-s/XDuckDB/actions/runs/48970737869) 公开 HTML 终态五个 Job 全部成功，`test` 37m4s，冻结页 SHA256 `48bb4a8d4be681ad61e80df1f9648f34c4be6605edcf8a3133750ae4acfa05d7`。final-image Artifact ID `16616276809`、ZIP SHA256 `6995e15c06056421689921cdf4ad1fbedd6e3222e12e57d6138f8f8e77eb49a6`，image ID `sha256:a2b4f2ccb95a1f7b020f53152405068c2a6a5ccf416eebdd0464bd784cdd5f88`，image tar SHA256 `86bfa441a3be8080307f727bceacd190cc85586cfe0336e0aec40a3a3d08cae9`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`。reference ID `16615680480`、ZIP SHA256 `b23601a7ccae0460a342b805d5b5a2b7a9e9bad1223fbeac1e7e77d9c1049e9c`，QueryId `20261212_115122_00005_xawdw`；main/test ID `16616886000`、ZIP SHA256 `83500ddc8158cf851507000bd8ca2e6ea439643c1be18de5659e82cc27418152`；native-compose ID `16615453797`、ZIP SHA256 `9eb49b9c19a635ca4f04582d3cbd0c0d8dcd52c8fb2a91f406b41b0d9bbc8af5`；R639 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN139_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run138 相邻闭合基线 / R639 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@0d6d5b37d168930a787fa34be170c395b97325d9`（Run138 [`48970675963`](https://github.com/enjay-s/XDuckDB/actions/runs/48970675963) 五个 Job 全部成功，冻结页 SHA256 `cc02d68dc84f6b19511e3a766e13c07e4c07a325f3433c257003fab55d8f3282`；四件 Artifact 均严格复算通过，`ERROR_COUNT=0`。该结论只绑定 Run138，不能迁移给 Run139。） |
| XDuckDB Run137 已闭合基线 / R632 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@77605aad25e5a7aec99cb7c8e16ee6eee8ecd7da`（`Document Run136 artifact closeout`。Run137 [`48966752706`](https://github.com/enjay-s/XDuckDB/actions/runs/48966752706) 公开 HTML 终态 `Status Success`，五个 Job 全部成功，总时长 36m34s，冻结页 SHA256 `ea85887776855332bd65cf8bf0a566b6911599ef7b046fd5ea68e5e926452125`。final-image Artifact ID `16614491203`、ZIP SHA256 `d738e03b1619b151e1b7cce002b0e3df455b1e5a822b1b3c124a09b2b983eacf`，image ID `sha256:cf405a741cb29fcc0e33547a852ec6245b30b865f792272e29fe8850ba40db8e`，image tar SHA256 `91dc546f552d5faa832eb4a1bbd79a3f450715747add4db99ec0736084e7a203`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`。reference ID `16613522569`、ZIP SHA256 `c1db86d397c937357721fdb6580e52a34f2a5995f7545bc19a1a17dab842d86e`，QueryId `20261212_110737_00005_xu9tw`；main/test ID `16614823520`、ZIP SHA256 `1e55e47cde5c8dd7ee9af6ec3493ecb0ff260c7052860eff1c6fcf1088befe48`；native-compose ID `16614896267`、ZIP SHA256 `0cdbdff2210aa55d46b18261b4e6096e6bdb2f4edf7326828539128b2de5d97a`；R632 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`。状态为 `PASS_LIMITED_SCOPE_RUN137_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run136 上一闭合基线 / R631 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b5937be8998e5ffc876087bf411fea683fb96cad`（Run136 [`48962225504`](https://github.com/enjay-s/XDuckDB/actions/runs/48962225504) 公开 HTML 终态 `Status Success`，五个 Job 全部成功，总时长 35m20s，冻结页 SHA256 `832a01cd89768e94b7f2039f1b1ae0ca13f3dd014a7138e022e4a525764dd856`；四件 Artifact 均严格复算通过，`ERROR_COUNT=0`。该结论只绑定 Run136，不能迁移给 Run137。） |
| XDuckDB Run135 已闭合基线 / R630 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@8d36220d4da6faddd0f555ae3edf7fa2dda33bab`（`Document Run134 artifact closeout`。Run135 [`48958274492`](https://github.com/enjay-s/XDuckDB/actions/runs/48958274492) 公开 HTML 终态 `Status Success`，五个 Job 全部成功，总时长 37m38s，冻结页 SHA256 `f645c12aef7c4f8e477930d67453bb1de936fa3dea22a3435b1390c13ac8bd0d`。final-image Artifact ID `16610812617`、ZIP SHA256 `c747d7f0e8eedc4a4130b8c7844d4126156d11338f897b64c30af9d6d74266ee`，image ID `sha256:874d6c8eb4007fad3d86f9f32de8bc581518ae326045e36bc79f51c4706cdd1f`，image tar SHA256 `1c4c01f114689887b8de9d4b5d72781669f9b01503878481c62842762873e754`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`。reference ID `16609763968`、ZIP SHA256 `bf937279435c8201bdf35780aa68f831c2543978411a16421dd646c4d58b4eb7`，QueryId `20261212_093414_00005_wvv9p`；main/test ID `16610977551`、ZIP SHA256 `e18bc849cffeee01194f93129e01bfded3297b16bcd00f7ab7d9d01680129f56`；native-compose ID `16610782865`、ZIP SHA256 `6bb9b6b1a8028a38d8914e5fceb90b49e198aa62790b87688e0ea38fbb0904dc`；R630 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`，reference 日志为 `jdbc.password=[REDACTED_SECRET]`。状态为 `PASS_LIMITED_SCOPE_RUN135_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run134 已闭合基线 / R629 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@989d20983d6ee4416db8d4292696b14354f8de07`（`Document Run133 artifact closeout`。Run134 [`48954193513`](https://github.com/enjay-s/XDuckDB/actions/runs/48954193513) 公开 HTML 终态 `Status Success`，五个 Job 全部成功，总时长 36m58s。final-image Artifact ID `16608634806`、ZIP SHA256 `37e9a903fa9ad7e91e55736c7d4cd847345ce27bdc3f3b2f433e6d000118ca95`，image ID `sha256:a9440e0e8dde055a456f39d2c1e3277d04192638f90ff830bf6895d2f4301a88`，image tar SHA256 `c4770b1e653156565ab95191e56f2d13e07660e500e2540adc16d36ffcf95767`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`。reference ID `16607689671`、ZIP SHA256 `584c4016e8a51c22b30a14fe0c4672f585facd3c6bcf4ce231dea66306da6dd5`；main/test ID `16609642550`、ZIP SHA256 `5aa05a02695d7a1e2b239f7250d84b6452b5ba94aeca06d2f5a54a1bcf3f736b`；native-compose ID `16608419514`、ZIP SHA256 `bb8dd77be29a81768438f680ecf258de4f2ea0b6f2c54f12bb50db57f0cb3e54`；R629 复算 `ERROR_COUNT=0`，四件 Artifact 脱敏扫描 `PASS`，reference 日志为 `jdbc.password=[REDACTED_SECRET]`。状态为 `PASS_LIMITED_SCOPE_RUN134_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run133 已闭合基线 / R628 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b67824f85f422d732357dce4ea95f76036482a25`（`Harden Java reference log redaction`。Run133 [`48950626786`](https://github.com/enjay-s/XDuckDB/actions/runs/48950626786) 公开终态 `completed / success`，五个 Job 全部成功，总时长 29m40s。final-image Artifact ID `16607242872`、ZIP SHA256 `484c15f4d60ac8894b16f9f2311bb0633d99a86851f8c8394e1cf1deb02cd848`，image ID `sha256:17c0ff778f94b50e2e0694ca22dc79c9f621889d039a81e684d80433793fa0ba`，image tar SHA256 `9f0aad9e26534267a130f0ad81971eaa0b82d327edd819eeae13769ca4f59f94`，Grype Critical/High `0`，Medium `60`、Low `7`、Negligible `2`、唯一漏洞 ID `37`。reference ID `16607041923`、ZIP SHA256 `d5dae830a8b3edd08f616a8ac98545f3f971d6359d349f8c0c19a28d6587479a`；main/test ID `16607906708`、ZIP SHA256 `e28f634c9ddc6f1694e7fe5b87d1bed92b67e703951ee3c4f0f9519a0f2091c4`；native-compose ID `16606874724`、ZIP SHA256 `f2844e09d0297d2bde8147458be6768852b063f6556a3f68f50f1ee18fd3bb47`；R628 复算 `ERROR_COUNT=0`，reference 日志为 `jdbc.password=[REDACTED_SECRET]`。状态为 `PASS_LIMITED_SCOPE_RUN133_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run130 已闭合基线 / R621 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b463f6bc6d24fdd5a3633c81f84ba86cf999319e`（`Document Run129 artifact closeout`。Run130 [`48942642135`](https://github.com/enjay-s/XDuckDB/actions/runs/48942642135) 公开终态 `completed / success`，五个 Job 全部成功，总时长 28m2s。final-image Artifact ID `16604162306`、ZIP SHA256 `4296be7bbf7cf7b9ec5f71efb21d21d1db7ac34447f7040944a4503dfa043cdb`，image ID `sha256:84dca9e64115f00fb12517403b6629883b3dad93fab0c50be34db3a3f7800fb4`，image tar SHA256 `8beea44ba5fcbe17564dfb04b9c2a60f25fa7bd4f710a5c8d25f39d13a1d3220`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16603173285`、ZIP SHA256 `1cfdd4222819b0aea2d61d8280e7b1232cd1ce9e4608cff3680293774f9feb7f`；main/test ID `16603723525`、ZIP SHA256 `c10180614a4114a629293f280d57cca8d6673bdf3feeddf7a278fcb7532b0837`；native-compose ID `16604217871`、ZIP SHA256 `0f371f1c868edb3741ee46994f000534b316ca8300cf631ee397af89934cd6f9`；R621 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN130_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run129 已闭合基线 / R611 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b563d4ef6a6de51b887ccf720e535778f2a89d94`（`Document Run128 artifact closeout`。Run129 [`48939207411`](https://github.com/enjay-s/XDuckDB/actions/runs/48939207411) 公开终态 `completed / success`，五个 Job 全部成功，总时长 28m24s。final-image Artifact ID `16602965048`、ZIP SHA256 `e8f3c342550b80456928bac07a5aeceef11d73d16037ed6b71bd8a01f8a6e397`，image ID `sha256:66bade8a8e297f148f95917a8ad943b9800f35e3672166ddeff2f8c69c71d24a`，image tar SHA256 `40116670345214e4093a9adf057dc89d58647f48443442a822763e2c0208d8b9`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16600814707`、ZIP SHA256 `8a8cda33f7cae9562eee894bc0155340a73787c1efabf72caaa6b89cbc5b4acc`；main/test ID `16602708486`、ZIP SHA256 `b5f52a1e7eb84aabfab5f68118ebff35a22a1c3f90dba0d36f14aa43b5718938`；native-compose ID `16601988182`、ZIP SHA256 `a8335bfa9f7bd1785a194db33932d062bdea1f5acde7cc0a7c92917beef49794`；R611 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN129_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run128 已闭合基线 / R608 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@6930ec8cbf0f6a21d3ea28aace9ff251b9cf4a55`（`Document Run127 artifact closeout`。Run128 [`48936044323`](https://github.com/enjay-s/XDuckDB/actions/runs/48936044323) 公开终态 `completed / success`，五个 Job 全部成功，总时长 28m31s。final-image Artifact ID `16601052690`、ZIP SHA256 `6728090f718209b046bb7721e863f460fe34b0d86a1bcf6f96ae275861aa8ec4`，image ID `sha256:27aecabe1d35a7988b3cd21217f3eeb6cb7ebf3fe25ae1f23d17bd36122ca87a`，image tar SHA256 `210201abbc85b1102f811d086c48207bb64d2cb91c931c65c3151261a6a45497`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16599179873`、ZIP SHA256 `bacb6a97883402380404caf43ab5d53fb766ec00d46f479e239df0b288fe8dac`；main/test ID `16600344327`、ZIP SHA256 `7ff3e1a44d58779d53385a09cf18e8b3ccd3705e277061ca7c4ef6232afe756f`；native-compose ID `16600033943`、ZIP SHA256 `a2a26830b1998c9d2eeabe2a753806099f84e77dc48287caa62637596fcbc11c`；R608 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN128_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run127 已闭合基线 / R587/R589 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@a66cce009087ca71ee4f5f3c6135478a2708953b`（`Document Run126 supply chain baseline`。Run127 [`48932265454`](https://github.com/enjay-s/XDuckDB/actions/runs/48932265454) 公开终态 `completed / success`，五个 Job 全部成功，总时长 29m37s。final-image Artifact ID `16599397115`、ZIP SHA256 `dc9e06ed439e83edd33856a40597c3d40d2ac4f781d4797865dada7f16f7e963`，image ID `sha256:321834f50e6f65bdbd891336c1e18e839a78555392440c739c476f08187c50e0`，image tar SHA256 `895d70debe9662702213fc21472d5471f169ada2c21cb5176d2cf323784f1953`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16598263773`、ZIP SHA256 `a3bf695cd8cedc01dfb8ca9b86bf4d8ae470ba204891af1c6c6b148d661b9423`；main/test ID `16599389217`、ZIP SHA256 `46662f24e5a8a440f22f5455f473561fc3481105cf978d59de8a6cc676d7a700`；native-compose ID `16599536858`、ZIP SHA256 `f82a5102c6126f2847e9911e367416a9fa7c4d8c6a8d8f5c646126bca0afbd23`；R587/R589 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN127_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run126 上一闭合基线 / R586 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@f8272368cf61ff9bf26e877970f6f7e97fa4c226`（Run126 [`48928950985`](https://github.com/enjay-s/XDuckDB/actions/runs/48928950985) 公开终态 `completed / success`，五个 Job 全部成功，总时长 28m29s。final-image Artifact ID `16596933852`、ZIP SHA256 `b0bf733cbd261c47d7059101a62949de4e58825c4930495ef1c10c3800a9ee7b`；reference ID `16597276023`、main/test ID `16598367654`、native-compose ID `16598126515`；R586 复算 `ERROR_COUNT=0`。该基线保留为历史相邻证据，结论不能迁移给 Run127。） |
| XDuckDB Run125 上一闭合基线 / R585 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@278d378f5a930b9ad3f1b0f876648d619fcefa99`（`Document Run124 artifact closeout`。Run125 [`48925173772`](https://github.com/enjay-s/XDuckDB/actions/runs/48925173772) 公开终态 `completed / success`，五个 Job 全部成功，总时长 31m35s。final-image Artifact ID `16596237709`、ZIP SHA256 `9b2fd0f2ad0f990892af67d15ad399406e6a3af6ab425bda57aafae1f8869339`，image ID `sha256:c11d73d1db5d98a68c332d1756ae19e0b972cdacce7ab6f40a26631425f933e5`，image tar SHA256 `81029d96ce4f3ea0555f7541c3d7643e3b75b2e976506e17f78eabccb57aecc9`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16595745861`、main/test ID `16596407845`、native-compose ID `16596158300`；R585 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN125_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run124 已闭合基线 / R584 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@cc55fb3f6f5895846fe3826561a84d8f2f7ba299`（`Document Run123 artifact closeout`。Run124 [`48921507695`](https://github.com/enjay-s/XDuckDB/actions/runs/48921507695) 公开终态 `completed / success`，五个 Job 全部成功，总时长 28m43s。final-image Artifact ID `16594573178`、ZIP SHA256 `6fa2b17919173fd4b3f122aa9cf3220b25dc070bc2b09839c613e44b5b9e376d`，image ID `sha256:e4da71c630dd0b33d7e9a7d18f9b684b2aade0736500713b7619c368c8ba1d8f`，image tar SHA256 `eb84ca9ba2d930bd43717ae275f6e8245202a7920a64a5a51f6ddae312dc7d78`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16593941526`、main/test ID `16593754527`、native-compose ID `16594634373`；R584 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN124_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run123 已闭合基线 / R583 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@84aadcb4f0173e36b222474beb7ee254036ee32b`（`Document Run122 artifact closeout`。Run123 [`48916743878`](https://github.com/enjay-s/XDuckDB/actions/runs/48916743878) 公开终态 `completed / success`，五个 Job 全部成功，总时长 34m7s。final-image Artifact ID `16592716019`、ZIP SHA256 `569753487dbdeea3ed7b3b01ccb7561d010c894cf71f5f1f6f5ba26e8baec11a`，image ID `sha256:d0e46d8c84512f4ca7eb0deb1abf4fd35a86f05046dee7560a55ec5f91b96d87`，image tar SHA256 `1a65f9b5e87baa30fc40fb1dbe88a8c832da70a0ccead64204c9250e2623f7e5`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16590873776`、main/test ID `16593108316`、native-compose ID `16591677680`；R583 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN123_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run122 已闭合基线 / R582 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@b6a60de3edb7a94d2ea6ee5b37605cc50c13fc14`（`Document Run121 artifact closeout`。Run122 [`48912773663`](https://github.com/enjay-s/XDuckDB/actions/runs/48912773663) 公开终态 `completed / success`，五个 Job 全部成功，总时长 27m1s。final-image Artifact ID `16590489551`、ZIP SHA256 `8db7b2a843926030220087de0891539be991264e6dc6ae582fff3e0f9c90f827`，image ID `sha256:2ea79cff6c15a61b6ccc7f5082e77d3b456078f2bfe66f84962388c331ef5892`，image tar SHA256 `cc6ab4f83cfcc98f4a8746dc93461861a83a1cbe934ba4ecdf9b25497798364f`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16590270309`、main/test ID `16591275134`、native-compose ID `16590237593`；R582 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN122_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run121 已闭合基线 / R580 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@370a6db6509db2e4c1518329940495d9139fcaf9`（`Document Run120 artifact closeout`。Run121 [`48908533984`](https://github.com/enjay-s/XDuckDB/actions/runs/48908533984) 公开终态 `completed / success`，五个 Job 全部成功，总时长 28m19s。final-image Artifact ID `16588243675`、ZIP SHA256 `ad2ad6a76549f739dcb545f443b00c9b51a090eb1de118e12b433caf878e2e4d`，image ID `sha256:267c3b3389a3ae5406ebacf47493f3c52cf297d352e62ede17191c7e927ef379`，image tar SHA256 `4ab6c2a22b979a0789480e4f4e6e8af07b54116b289df8df7f0c08bbd33c7956`，Grype Critical/High `0`，Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`。reference ID `16587841335`、main/test ID `16588259569`、native-compose ID `16588168165`；R580 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN121_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；企业生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run120 已闭合基线 / R579 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@f749f6eb0ab19fd0a066215e631124fc48a8c682`（`Document Run119 artifact closeout`。Run120 [`48903148725`](https://github.com/enjay-s/XDuckDB/actions/runs/48903148725) 公开终态 `completed / success`，五个 Job 全部成功，总时长 36m17s。final-image Artifact ID `16586601719`、ZIP SHA256 `c65a19c3b779f6221c49a54a97460364608531907e0ec036d5d05812faf75df2`，image ID `sha256:b7b7d49a3319f39f5df7f2aca6e8edf767a247af92cf3840d0c8871c4330bb16`，image tar SHA256 `34f603c5daf674bd8e12ebeb2a18e8746f009adf7a1c4448df7ca95ca4f10205`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`，`SHA256SUMS` 与 Critical/High gate 复跑通过。reference Artifact ID `16583978645`、ZIP SHA256 `e1c72e069ecc5ce0bf5f61ab2b8cbdff3399d3f7c664512fc1bced4f1532a606`，QueryId `20261212_000700_00005_m4in6` 行集一致。main/test Artifact ID `16586239204`、ZIP SHA256 `cbff0ea29247a833dc28be2709d39fd54f64c9cce12534f44f70a530c63ed430`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16585958012`、ZIP SHA256 `9fa602bbe22b3900d9515d456d00ca808dc4155fd89d2307643d103b78b6a613`，TPC-H `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过，`run.log` 仅见 `[REDACTED_REDACTION_HANDSHAKE]`，私钥、云密钥和 Bearer token 模式复扫为 `0` 命中。R579 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN120_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一漏洞 ID、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run119 已闭合基线 / R578 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@69b36387f3f3d6da6289ace5dcfa609bfbb30ca2`（`Document Run118 artifact closeout`。Run119 [`48897971801`](https://github.com/enjay-s/XDuckDB/actions/runs/48897971801) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16583970466`、ZIP SHA256 `10fb1ba588b7a3be46928ad69d9e9df61768d473d3f31e8b452989594a73d7f5`，image ID `sha256:be910e5277e105ae4abc3dedf2ecb05ffd223893436a2aa009cf652e98de6fca`，image tar SHA256 `b82c93baa6a66d001a8d4bc51c11ce8edc410f0cf0536b4b91c181456fa902fd`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`，`SHA256SUMS` 与 Critical/High gate 复跑通过。reference Artifact ID `16581462160`、ZIP SHA256 `d1ddce9cc89943bcd1dbeb0aa950fce0e18c3330947744f8c5729f5d2db0f4c8`，QueryId `20261211_232842_00005_d9yck` 行集一致。main/test Artifact ID `16584548686`、ZIP SHA256 `ab0a8893fcc531f74bf47d721ee11e1d7cf698563d2b0fa53d5b15866215ea18`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16583501137`、ZIP SHA256 `a083fb11282706903f9f4bcb27726cfaa529f991a2dd6b3af6e077b9c07c68a0`，TPC-H `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过，`run.log` 仅见 `[REDACTED_REDACTION_HANDSHAKE]`，私钥、云密钥和 Bearer token 模式复扫为 `0` 命中。R578 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN119_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一漏洞 ID、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run118 已闭合基线 / R577 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@9f4465cdfe01342e0694389532d3fdfd59be2d2f`（`Document Run117 artifact closeout`。Run118 [`48891914328`](https://github.com/enjay-s/XDuckDB/actions/runs/48891914328) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16579613290`、ZIP SHA256 `ab762ae547f32076a685feba213bbb47e6b2dc9139f863236e4922183745c528`，image ID `sha256:4117975004636de343b00f77d6f22c9f184b24c45aeea6c5d2f4b0dea5847541`，image tar SHA256 `8d4a7933f1b9f5ec0704526969614e8a00ec42662e16bc75f5a16fe46cfcc2f4`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`，`SHA256SUMS` 与 Critical/High gate 复跑通过。reference Artifact ID `16578646181`、ZIP SHA256 `d230209e80847169c2a1860a7f0d938eaa186d0f73d50f5dab44ba50e9e25ff7`，QueryId `20261211_224647_00005_uqg2x` 行集一致。main/test Artifact ID `16581796297`、ZIP SHA256 `ca9901b24d9525c203412e2932544f7c49b9a94e070c346bd1b1b543902b4ab5`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16579358687`、ZIP SHA256 `61987f9cdf338040b9df19bdfd806da3ced996cb6e2df8d049641b3072eb5882`，TPC-H `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过，`run.log` 仅见 `[REDACTED_REDACTION_HANDSHAKE]`，私钥、云密钥和 Bearer token 模式复扫为 `0` 命中。R577 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN118_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一漏洞 ID、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run117 已闭合基线 / R576 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@1f08aab445be63a7466bca9a0bf8ae8494d9ed58`（`Document Run116 artifact closeout baseline`。Run117 [`48885980447`](https://github.com/enjay-s/XDuckDB/actions/runs/48885980447) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16573999788`、ZIP SHA256 `fd23299eff6cf1cdc7bdc6d50a2d1b5e850de825842f5c1c1d0f7057b7a9c289`，image ID `sha256:0350d65efb95bea477d639ada57c0519eb182c7c4157d3af8af5e214d53e7f02`，image tar SHA256 `0c78e7b43af54f2542742fd685638c3dd24a15f8f5d15c4cb8ef13a9695fd1da`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一漏洞 ID `38`，`SHA256SUMS` 与 Critical/High gate 复跑通过。reference Artifact ID `16574266944`、ZIP SHA256 `4561bf62d13b291e7a0b5d409ac70ac3c0c78c6288ba61d4be71f7d149db6d43`，QueryId `20261211_220912_00005_7phbh` 行集一致。main/test Artifact ID `16578180063`、ZIP SHA256 `96381c5fb7997e5fbf93a741ffffe79469bae993fa3246991629702360290bed`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16575214636`、ZIP SHA256 `af0e149b27591036822045e6bef3721afc7ca9bf78567dc8dd73256635e722b7`，TPC-H `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过，`run.log` 仅见 `[REDACTED_REDACTION_HANDSHAKE]`，私钥、云密钥和 Bearer token 模式复扫为 `0` 命中。R576 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN117_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一漏洞 ID、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run116 已闭合基线 / R575 四件 Artifact 严格语义、脱敏与 Grype gate 闭合 | `main@0703bd72327bf4c03520b02f7f99fb64fe78046d`（`Refresh pushed redaction run state`。Run116 [`48880278835`](https://github.com/enjay-s/XDuckDB/actions/runs/48880278835) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16571609878`、ZIP SHA256 `2a197253ee36a3508352b8fe32b5ce918fc65cb51abb2747f22ea1d86de30fe8`，image ID `sha256:12226ff3b77de14b92d079e50a256ee8ff937f5b37d16376101387a6d1c3ef96`，image tar SHA256 `867494ddcfa85bf5985e1bb724b4691c9b3a015aa9083249744f25d7d888b5cc`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，SHA256SUMS 与 Critical/High gate 复跑通过。reference Artifact ID `16572341107`、ZIP SHA256 `5099480307a92253895bb7d5e843076a8dfbedefcde71ead9170db8f4cc88e48`，QueryId `20261211_213407_00005_pgg9n` 行集一致。main/test Artifact ID `16572892627`、ZIP SHA256 `2e0884ae113c058762cc35616c19e014caabd09c91486afe1099d19547297222`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16573586282`、ZIP SHA256 `e00f14738ce2c6a1d978628382e3c1e3840fcd025071cf0a087892bec8eb9148`，TPC-H `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过，`run.log` 仅见 `[REDACTED_REDACTION_HANDSHAKE]`。R575 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN116_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB 供应链人工核对基线 | `main@82cec68ecef6d3be9b6b829a154fc31ed6edb197`（历史审计基线） |
| XDuckDB Run114 已闭合基线 / R574 四件 Artifact 严格语义与 Grype gate 闭合 | `main@ebf644a46ba1f3ad9210dd843b84959e9ec5a076`（`Fix precreated compose output directory`。Run114 [`48872444356`](https://github.com/enjay-s/XDuckDB/actions/runs/48872444356) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16568274347`、ZIP SHA256 `9d1d04703871ed217a4761ca338275d481da8faab326157c77318b4ccb38799d`，image ID `sha256:ffed3b319abf4a7c859748452b05d8c1675b434fce7891e1f692527da57cb487`，image tar SHA256 `ed71454f06878873c73e99559908597a9c9306c8dc0713449941102ed82eafc6`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，Critical/High gate 复跑通过。reference Artifact ID `16568610375`、ZIP SHA256 `e3a696039c010f4bca8d1abcf2901fb590820e0826b3f466204198befcb5a955`，QueryId `20261211_204832_00005_zhc69` 行集一致。main/test Artifact ID `16571725445`、ZIP SHA256 `9fb3193356909c2432bad8a9458543178e6065aa4e93d96b60212485c70ac837`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16570270441`、ZIP SHA256 `5857ae3f9c1018d989dcfc7ca1ba67699edcb05f9641b46b4b12e2292eea3434`，TPC-H SF1 `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过。R574 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN114_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run110 已闭合基线 / R565/R566 四件 Artifact 严格语义与 Grype gate 闭合 | `main@193f8b18f910e49c582a1a26fef6286721596859`（`Document Run109 artifact closeout`。Run110 [`48857052828`](https://github.com/enjay-s/XDuckDB/actions/runs/48857052828) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16561978325`、ZIP SHA256 `42a2a529f78a41d5d55a249ad1d3d4fc264ef4c85de0f7adedc70c7fc29d5c52`，image ID `sha256:81c01d714f592779742fd3f77446275350c4598f69050d12bab1277ee5545344`，image tar SHA256 `6787f4be95a03fe9bff8928bc9461746f19d4a567165a49564aeb45367ce64f1`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，Critical/High gate 复跑通过。reference Artifact ID `16562175165`、ZIP SHA256 `fc13484f5cb5e24498f9d76367d4eb934d3ab592b4adc6ca4c66ee0e83baa24d`，QueryId `20261211_192116_00005_qbhft` 行集一致。main/test Artifact ID `16563781478`、ZIP SHA256 `97c5f2e438286d7ac87a36e5aafec6b67cce2eb6a0abf447e0063da2ed97a65f`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16562649879`、ZIP SHA256 `c79ef6aa061dff09616c642f810adaaed602f7db1766b561cfa7b9c24716b296`，TPC-H SF1 `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过。R566 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN110_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run109 已闭合基线 / R563/R564 四件 Artifact 严格语义与 Grype gate 闭合 | `main@4386c5da7734355ac251404078d480eec9620462`（`Document Run108 artifact closeout`。Run109 [`48849043155`](https://github.com/enjay-s/XDuckDB/actions/runs/48849043155) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16558788370`、ZIP SHA256 `f3df190b8b4abf98908f98dfaac6cefc5fc2ddf5af4974842b0368f95205c074`，image ID `sha256:077edab40c057088dec833f9fd66f65a55f28fb01318359a307bd90f1f405a05`，image tar SHA256 `771bdabda75edfaa8d21c6b6483a05edd397ac98238cc8f1ebd129073ecc2d33`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，Critical/High gate 复跑通过。reference Artifact ID `16557424281`、ZIP SHA256 `747908a6acaf6985bea5a6ca38ee028bd05e46f3757fc510f2e3bd306e123221`，QueryId `20261211_183714_00005_npswk` 行集一致。main/test Artifact ID `16560555830`、ZIP SHA256 `55932214782a2505a0e7f05eeb0d0864d9be83a254299d904f6948f03caccfc7`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16559218764`、ZIP SHA256 `8d10eec4e3af7a1e205324b70bac6d4fed10e7b2bc7a353dbb164f5161b3c41d`，TPC-H SF1 `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过。R564 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN109_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run108 已闭合基线 / R560/R562 四件 Artifact 严格语义与 Grype gate 闭合 | `main@c4c7259a5b3ad921f0f84645d2b5f262e43f2618`（`Document Run107 artifact closeout`。Run108 [`48842484397`](https://github.com/enjay-s/XDuckDB/actions/runs/48842484397) 公开终态 `completed / success`，五个 Job 全部成功。final-image Artifact ID `16555762717`、ZIP SHA256 `0103f9d8fe36e115e23c531ddd7d5d1e56e7f5eb2614dc9ce1a95b08298e375e`，image ID `sha256:ae5cc842e4cd2300b0d58fd26bb8fe4d6ca090d86693b19cf256b5711942b868`，image tar SHA256 `4b78511ef89bf196826f7caa383e967b8a8f4bf814d32b349c1d1d92eb8a424a`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，Critical/High gate 复跑通过。reference Artifact ID `16552394320`、ZIP SHA256 `9ae2a3061fb84bea3507eff541fe5225520d2deb12ea87ba460c6db80a41dc75`，QueryId `20261211_180129_00007_u6nta` 行集一致。main/test Artifact ID `16556318054`、ZIP SHA256 `e73470c96b236ef5350cf47562963f326f9cba4a399c790f22dd8201b52d9b38`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16556066859`、ZIP SHA256 `aa55ab89bdc837374d02df0b9aab42bd3288198e16812348ba62630b6cc5c101`，TPC-H SF1 `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过。R562 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN108_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run107 已闭合基线 / R557/R558 四件 Artifact 严格语义与 Grype gate 闭合 | `main@49bccbdf404b9fde41130418bd07fc73cbfba691`（`Document Run106 artifact closeout`。Run107 [`48833612569`](https://github.com/enjay-s/XDuckDB/actions/runs/48833612569) 公开终态 `Success`，五个 Job 全部成功。final-image Artifact ID `16552137649`、ZIP SHA256 `a23889160b6c1dd02eb534ed6b443e71622b9a5cc0557eb6f15ae3ed72b42554`，image ID `sha256:3206d4b7d977f9bd52edd5656e0c1e06272af0b79d830b8f4f0c123c571c970f`，image tar SHA256 `4ebbb4a75e7318c177012b9559bf868bffb782b0ef25f61bec80486b267b82c1`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，Critical/High gate 复跑通过。reference Artifact ID `16548867405`、ZIP SHA256 `1156a1ace483037000bad99d1e5dedaa59dca1f44392903fddabf9ea24f7520f`，QueryId `20261211_171340_00005_44ahr` 行集一致。main/test Artifact ID `16553591668`、ZIP SHA256 `d3f8fb5a3df43bff974b90409c919f2e59d3705808ec606b9f616ed1be751e1d`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16551474207`、ZIP SHA256 `4af4fccbe55fd2684ac8e39587b7b098ee114ed426f8b316f81d1e262d578351`，TPC-H SF1 `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过。R557 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN107_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run106 已闭合基线 / R546/R547 四件 Artifact 严格语义与 Grype gate 闭合 | `main@58b63f9f9e403b794917cfd8569ababd7f43cb8c`（`Document Run105 public closeout`。Run106 [`48823923093`](https://github.com/enjay-s/XDuckDB/actions/runs/48823923093) 公开终态 `Success`，五个 Job 全部成功。final-image Artifact ID `16545536608`、ZIP SHA256 `18b0ed799bbd394d59cd50abf8e372a8ea23a75fab589e080796883105f5d682`，image ID `sha256:7ab31c91522c4547cad0f2a85c941448711ec5da6ad719906d67374344627ddc`，image tar SHA256 `0b5bfa998a6a2ebb76742360829089c8a49f98189b6aa125db946e72f51ecf72`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`、唯一 CVE `38`，Critical/High gate 复跑通过。reference Artifact ID `16542353557`、ZIP SHA256 `579ccab124e0d6d098933565433060fadc98bd6bcfc5b1043a139f482b415fd8`，QueryId `20261211_162215_00005_i2825` 行集一致。main/test Artifact ID `16545423936`、ZIP SHA256 `5866c9236a11c456485f8cb4a325f5477758a3682c7cc49874dcd6de5eef22c7`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，JDBC 39 组与 S3 40 组确定性行多重集比较 `0` mismatch。native-compose Artifact ID `16546421043`、ZIP SHA256 `4914af120ca3e57f01b657c679cecafaec9b5af5c22a50fc2927f3e9c1b9bcc3`，TPC-H SF1 `22/22 PASS`、8 张表 snapshot 匹配、15 组行多重集比较通过。R547 复算 `ERROR_COUNT=0`。状态为 `PASS_LIMITED_SCOPE_RUN106_PUBLIC_CI_FOUR_ARTIFACT_AND_STRICT_SEMANTIC_RECHECK`；Medium/Low findings、38 个唯一 CVE、Trino runtime findings、SPDX NOASSERTION、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run105 已闭合基线 / R536/R543 四件 Artifact 内容与 Grype gate 闭合 | `main@38379af4d5b29b9561dfc984adad1bd8b744d87e`（`Document Run104 CI and artifact closeout`。Run105 [`48809253315`](https://github.com/enjay-s/XDuckDB/actions/runs/48809253315) 公开终态 `Success`，五个 Job 全部成功。final-image Artifact ID `16538390128`、ZIP SHA256 `32d782c8bac9eaaeb9655c33a692b87c55c4062082cc369aaac2c53cbec6d11c`，image ID `sha256:8e19027a7854acc26ca353fc819e8cfa2712573499f41b9ef37a034b259d4f14`，image tar SHA256 `5e7dad811241d7a0dfde0f656fb13643941a95085e3fadb3cd458ecf2ff09f80`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`，Critical/High gate 已在 Run105 实际执行并成功。reference Artifact ID `16536850175`、ZIP SHA256 `b25a5d4e9e66389205b8cf358cabcd58de8a40a0857caab0dd60c3e7e90df5d4`，QueryId `20261211_150511_00005_b4weq` 行集一致。main/test Artifact ID `16539915289`、ZIP SHA256 `84d2a00279c79927b2f02b219c1c1a7a126dd43bcb8eabde1295ef5008640635`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，79 组 JDBC/S3 行多重集比较 `0` mismatch。native-compose Artifact ID `16537192589`、ZIP SHA256 `c4b65d82a693d5b17b62307121e1207ef3d03daf863e9567e35d815d377750b8`，TPC-H SF1 `22/22 PASS`、72 个 Task `FINISHED`。状态为 `PASS_LIMITED_SCOPE_RUN105_PUBLIC_CI_FOUR_ARTIFACT_AND_GRYPE_GATE`；Medium/Low findings、Trino runtime findings、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run104 已闭合基线 / R534 四件 Artifact 内容与 Grype gate 闭合 | `main@bad5a143bc2c2b9392263432b1af588d41746a22`（`Harden Grype gate malformed match handling`。Run104 [`48801911834`](https://github.com/enjay-s/XDuckDB/actions/runs/48801911834) 公开终态 `Success`，五个 Job 全部成功。final-image Artifact ID `16534058730`、ZIP SHA256 `73e3ff35fc011939e6be01d3b37cc3d853a31a920d5f617e7b81179978cb17d4`，image ID `sha256:a785dfcd76f6144bee5e4ae174718a6610e2b31be49a5a45186a56d6740ea9ca`，image tar SHA256 `7916cbd8233ab038537a9f731e63d02aea124545e656fcaa7094b04fa2132e00`，Grype Critical `0`、High `0`、Medium `61`、Low `7`、Negligible `2`，Critical/High gate 已在 Run104 实际执行并成功。reference Artifact ID `16529978040`、ZIP SHA256 `72f1a74620f882132b5789431a88d16447637e09cff6b7f1ff048e1c88373b66`，QueryId `20261211_142513_00005_8guj9` 行集一致。main/test Artifact ID `16534634909`、ZIP SHA256 `828ad8d82bd2ed79ad006457b6be3882a3b66b52f4c8a06c6773352b64c3e49a`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，79 组 JDBC/S3 行多重集比较 `0` mismatch。native-compose Artifact ID `16534757374`、ZIP SHA256 `f9351bf84f0b6cc03a1638c1f33f162eb3333a4171008217bf40a49209e1e50d`，TPC-H SF1 `22/22 PASS`。状态为 `PASS_LIMITED_SCOPE_RUN104_PUBLIC_CI_FOUR_ARTIFACT_AND_GRYPE_GATE`；Medium/Low findings、Trino runtime findings、formal VEX/security acceptance、平台保护和生产供应链准出仍为 `PARTIAL`。） |
| XDuckDB Run102 前一闭合基线 / R531 四件 Artifact 内容闭合 | `main@90bc5ab9789ce2657b635197172b89a06a2d4a0f`（`Update final image packages`；Run102 [`48789297298`](https://github.com/enjay-s/XDuckDB/actions/runs/48789297298) 公开终态 `Success`。final-image Artifact ID `16525996761`、ZIP SHA256 `c1c6b579402e859f2394130f87f2846d1b0f9ad4acd006d6e2d699e856868717`，Grype Critical/High 均为 `0`，但新增 Critical/High 阻断脚本尚未在该 Run 执行。reference ID `16524643688`、main/test ID `16527380407`、native-compose ID `16526898139` 均已内容复算。该基线保持为历史相邻证据，结论不能迁移给 Run104。） |
| XDuckDB Run100 已闭合基线 / R524 三件 Artifact 内容闭合 | `main@0340d0dba3f70f505a05681d71600331673a0f11`（`Record Run99 artifact closeout`；相对 `e0804d4` 只修改三份仓内 docs 与 `docs/dependency-manifest.json`。Run100 [`48752153932`](https://github.com/enjay-s/XDuckDB/actions/runs/48752153932) 公开终态 `Success`，四个 Job 均成功。reference Artifact `trino-484-iceberg-reference` ID `16504206272`、ZIP SHA256 `1f828ed121f745424a4c0f0228b52a1137cc1d13b8b54a5d19334bdf2710d91f`，QueryId `20261211_091520_00005_4imxb` 行集一致。main/test Artifact `trino-484-xduckdb-iceberg` ID `16507102794`、ZIP SHA256 `b7bbeddfe3d9ceae483526a6c59fe2ed38dd3cb3d952c85fe6c39e9ed4cab58a`，`worker_source_commit=0340d0d`、`worker_source_dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory/post-load/snapshot/probes/JDBC/S3 差分合同通过。native-compose Artifact `trino-484-xduckdb-native-compose` ID `16507906340`、ZIP SHA256 `e63cd5d4b075f8101809b094c2b12976e95f3b23fbd6cd0f5eca0707735a5210`，TPC-H SF1 `22/22 PASS`、snapshot readback `8/8` 匹配、写拒绝为 `PERMISSION_DENIED`。状态为 `PASS_LIMITED_SCOPE_RUN100_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`；该历史基线尚未包含后续 Run101/Run102 的 final image Artifact，不能迁移本结论。） |
| XDuckDB Run99 已闭合基线 / R500 三件 Artifact 内容闭合 | `main@e0804d4add5b2467d5a18ef6895a7285b00f0be2`（`Record Run98 artifact closeout`；相对 `2c8b9f0` 只修改三份仓内 docs 与 `docs/dependency-manifest.json`。Run99 [`48745810546`](https://github.com/enjay-s/XDuckDB/actions/runs/48745810546) 公开终态 `Success`，四个 Job 均成功。reference Artifact `trino-484-iceberg-reference` ID `16500249108`、ZIP SHA256 `b616ca9755946f07a8b6aa79eb3df719abdfc9e9ecde9240444f20a26cc9953c`，QueryId `20261211_083407_00005_ktuwm` 行集一致。main/test Artifact `trino-484-xduckdb-iceberg` ID `16502318538`、ZIP SHA256 `182a113fe84d50ff2bc7ab1a98345b319966353b60a3002494f87f81965a39d9`，`worker_source_commit=e0804d4`、`worker_source_dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory/post-load/snapshot/probes/JDBC/S3 差分合同通过。native-compose Artifact `trino-484-xduckdb-native-compose` ID `16503196464`、ZIP SHA256 `eb3dc9c1d0e3d6ed348ce5eba4355d67eb6268ee8f9e14a87b0e25ba3b546dce`，TPC-H SF1 `22/22 PASS`、snapshot readback `8/8` 匹配、写拒绝为 `PERMISSION_DENIED`。状态为 `PASS_LIMITED_SCOPE_RUN99_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`；final image SBOM/Grype、formal VEX / security acceptance、平台保护和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。新的 closeout 提交触发的 Run 必须单独读回，不能迁移本结论。） |
| XDuckDB Run98 前一已闭合基线 / R495 三件 Artifact 内容闭合 | `main@2c8b9f01573c4e53eafcedae937cd9ab22994c69`（`Record Run97 artifact closeout`；相对 `792c548` 只修改三份仓内 docs。Run98 [`48739420430`](https://github.com/enjay-s/XDuckDB/actions/runs/48739420430) 公开页面终态 `Success`，四个 Job 均成功。reference Artifact `trino-484-iceberg-reference` ID `16498436104`、ZIP SHA256 `9a83bdedd9a214ee4b4c2933bc14f7d6fc1054c57ea799d0c9f19f4190fa6513`，`unzip -t` PASS，QueryId `20261211_075003_00005_cwj7d` 行集一致。native-compose Artifact `trino-484-xduckdb-native-compose` ID `16499581174`、ZIP SHA256 `7c23caf077d681e2797e1317f1d84ed9a94fdaf0569da95c1b2a428cef4725ea`，TPC-H SF1 `22/22 PASS`，8 张表 `8,661,245` 行、snapshot readback 8/8 匹配，写拒绝为 `PERMISSION_DENIED`。main/test Artifact `trino-484-xduckdb-iceberg` ID `16500770924`、ZIP SHA256 `72d77d0ec2d919824419162d6a926932c420292f0057712b405c517c99d2087e`，`worker_source_commit=2c8b9f0`、`worker_source_dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory/post-load/snapshot/probes/JDBC/S3 差分合同通过。状态为 `PASS_LIMITED_SCOPE_RUN98_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`；final image SBOM/Grype、formal VEX / security acceptance、平台保护和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。） |
| XDuckDB Run97 前一 HEAD / R486 三件 Artifact 内容闭合 | `main@792c5485502a4950e862beb80b32b8158f7ba7e4`（`Record Run96 artifact closeout`；Run97 [`48733549424`](https://github.com/enjay-s/XDuckDB/actions/runs/48733549424) 四个 Job 均成功。reference ID `16495901898`、ZIP SHA256 `5036eaa06a683597b5d7166d8f9a4b7e80f4cc8f08d2f9d9831bf18bab86e5bc`；native-compose ID `16497701259`、ZIP SHA256 `a9465f166804de2e2cb31eb55269b221c31ed536666e7170d1fb68abb4bc9aef`；main/test ID `16497684769`、ZIP SHA256 `ce61f996c5d7f2ba14f41e9d1f9ba2b0b420916360e04c6107e671c58b77c0eb`。状态为 `PASS_LIMITED_SCOPE_RUN97_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`，保留为历史相邻基线。） |
| XDuckDB Run96 前一 HEAD / R466 三件 Artifact 内容闭合 | `main@6ef1b8c49d48deaefed8c7429e6479441e00df6a`（`Record Run95 artifact closeout`；docs-only 提交，Run96 [`48728159071`](https://github.com/enjay-s/XDuckDB/actions/runs/48728159071) 公开页面终态成功。reference ID `16493226493`、ZIP SHA256 `a9e02dd332fe2f7f1d14f062fbc44a83e4a86c1d7f713fd12ca5578ffe7ccfa1`；native-compose ID `16495115612`、ZIP SHA256 `36d7f1085ac9af4a040e9cb7774b6d8b044b6790dcf34db8ecb1d537d286aa52`；main/test ID `16495446697`、ZIP SHA256 `6ca898c2fb934888cfcdf1ae5215b1fc50be95439d92b9e10748735d0b967bdb`。状态为 `PASS_LIMITED_SCOPE_RUN96_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`，保留为历史相邻基线。） |
| XDuckDB Run95 当前 HEAD / R455 三件 Artifact 内容闭合 | `main@c945e3510d3ce7d643e6e427e16c158350e711af`（`Record Run94 closeout and artifact evidence`；docs-only 提交，Run95 [`48722654917`](https://github.com/enjay-s/XDuckDB/actions/runs/48722654917) 已终态成功。reference Artifact `trino-484-iceberg-reference` ID `16489979577`，ZIP SHA256 / 页面 digest `b2553bb8ef5c595c044c49673059b65e7aa37f642ed5d4103428192dcf2abcd7`，QueryId `20261211_054330_00007_tq4cs` 行集一致。native-compose Artifact `trino-484-xduckdb-native-compose` ID `16492675245`，ZIP SHA256 / 页面 digest `f121ba0240daebdfce3de067011429fd728b862aee13f718165bac7374a25639`，TPC-H SF1 `22/22 PASS`，8 张表 snapshot readback 全匹配，写拒绝返回 `PERMISSION_DENIED`。main/test Artifact `trino-484-xduckdb-iceberg` ID `16492493602`，ZIP SHA256 / 页面 digest `cc7483a1b34e09bb994efe4aa65d4bff1f2ab25e36f4e27e51cc4b674e3ed979`，`worker_source_commit=c945e35`、`worker_source_dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory/post-load/snapshot/probes/JDBC/S3 差分合同通过。状态为 `PASS_LIMITED_SCOPE_RUN95_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`；final image SBOM/Grype、formal VEX / security acceptance、平台保护和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。） |
| XDuckDB 最后全绿非 docs-only 产品身份 | `main@f0d0de356e636eaa0a05a2b60ef07035aeacd3d1`（提交 `Fix portable workspace evidence references`；相对 `1375273` 修改三份 docs 与 `tests/docs_contract_audit.py` / `tests/docs_contract_audit_test.py`，修复 GitHub 独立 checkout 中 Codex 工作区外证据链接导致的 docs contract audit 失败。Run93 [`48713677606`](https://github.com/enjay-s/XDuckDB/actions/runs/48713677606) 已绑定该 SHA，R438/R439 读回公开页面 `failed=0`、`completed successfully=7`、`currently running=0`；R424 已闭合 reference Artifact `trino-484-iceberg-reference`，ID `16486309677`，ZIP SHA256 / 页面 digest `ba10d78d0efa78e26e3a6a26eac281f7b4d7b8a7f29804eafad5959b60997a9d`，QueryId `20261211_043116_00005_mfekr` 行集一致；R437 已闭合 native-compose Artifact `trino-484-xduckdb-native-compose`，ID `16487948844`，ZIP SHA256 / 页面 digest `b7ed7785edafd5280a52d282c77a1220e9486c69f7e378c1af2d0a682c5f4c68`，TPC-H SF1 q01–q22 为 `22/22 PASS`，递归状态 `FINISHED=779`，8 张表 snapshot readback 全匹配，写拒绝返回 `PERMISSION_DENIED`；R438 已闭合 main/test Artifact `trino-484-xduckdb-iceberg`，ID `16488772903`，ZIP SHA256 / 页面 digest `a67a68da2eb1026985dff9fa2f7bcdf3f2e94e88791df4689c8b3dc54ea4000a`，包内 `worker_source_commit=f0d0de3`、`worker_source_dirty=false`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，REST/S3 SF1 并发 `32/32 PASS`，query-memory 与 post-load q06 均 `PASS`。因此该产品身份的供应链 / CI 状态为 `PASS_LIMITED_SCOPE_RUN93_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`。final image SBOM/Grype、formal VEX / security acceptance 和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。） |
| XDuckDB Run94 全绿产品身份 / R447 三件 Artifact 闭合 | `main@abeb8e3316faae184d99a9ce1ff9d55646e03d85`（`Document Run93 artifact closeout`；docs-only 提交，SSH 推送后 `ls-remote` 读回一致；Run94 [`48718331068`](https://github.com/enjay-s/XDuckDB/actions/runs/48718331068) 四个 Job 均成功。reference Artifact `trino-484-iceberg-reference` ID `16489765048`，ZIP SHA256 / 页面 digest `6b624c7be0b0684389050d079f08f61ba0aef5b14e9f96175fcf76c730f49f52`，QueryId `20261211_050906_00005_eg6et` 行集一致；native-compose Artifact ID `16489818051`，digest `3f0adcdc21911fea8114476f5de86ea57e96e4a03567354fe8abddaf8b308e67`，TPC-H SF1 `22/22 PASS`；main/test Artifact `trino-484-xduckdb-iceberg` ID `16490522251`，ZIP SHA256 / 页面 digest `2d25f4173a40265a25123a4c0a79419cb203c315af45276b3f5d3f07d0826144`，`worker_source_commit=abeb8e3`、`worker_source_dirty=false`，tiny/SF1 TPC-H 各 `22/22 PASS`，并发 `32/32 PASS`，query-memory/post-load/snapshot/JDBC/S3 差分合同通过。状态为 `PASS_LIMITED_SCOPE_RUN94_PUBLIC_CI_AND_THREE_ARTIFACT_CONTENT`；final image SBOM/Grype、formal VEX / security acceptance、平台保护和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。） |
| XDuckDB 前一失败远端 HEAD / Run92 | `main@1375273622d611b8ed2de9160b954f4ac74a1b14`（`Document Run91 artifact closeout`；Run92 [`48710185085`](https://github.com/enjay-s/XDuckDB/actions/runs/48710185085) 绑定该 SHA；R421 读回 `supply-chain` job `149731222884` 已 `failed`，`java-reference` job `149731222478` 已 `completed successfully`；R422 读回 `native-compose` job `149731222920` 已成功并闭合 Artifact ID `16486203433`，ZIP SHA256 `df73afcc08c02cb2ada3b4fa89540800cf3ad4bc0000b28fb1d22226c4955474`，TPC-H SF1 `22/22 PASS`；R423 读回 `test` 仍运行且主链路 Artifact 仍未出现。失败直接原因是 docs contract audit 在 GitHub 独立 checkout 中把 Codex 工作区外证据链接判为断链。因此 `1375273` 供应链 / CI 状态为 `FAIL_PARTIAL_SUPPLY_CHAIN_FAILED_RUNTIME_TEST_STILL_RUNNING`。） |
| XDuckDB 最近闭合远端 HEAD / Run91 | `main@48b21a7cd6aadb7e4bad211a467ed9092b722736`（`Refresh DuckWorker evidence boundaries`；R408 的未提交 source / workflow / tests / docs 候选已由 `9a4fa20`、`caa0e03`、`48b21a7` 收口并推送。Run91 [`48705379475`](https://github.com/enjay-s/XDuckDB/actions/runs/48705379475) 页面已为 `Success`；`supply-chain`、`java-reference`、`native-compose` 与 `test` 四个 Job 均成功。R410 已闭合 reference Artifact `trino-484-iceberg-reference`，ID `16483781161`，ZIP SHA256 `d0c86758ce10bded6f0d6cb73c11b6346d332619c6a5d3261cddc5c589e3a270` 与页面 digest 一致，`result.json` 中 QueryId `20261211_032418_00005_ikc8d` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R414 已闭合 native-compose Artifact `trino-484-xduckdb-native-compose`，ID `16485100413`，ZIP SHA256 `9ad0c719e9d6ddb505699aca1b125ff4a992b2deb0370ffd72b42a9a823803c5` 与页面 digest 一致；包内 TPC-H SF1 q01–q22 `22/22 PASS`、native demo `6/6` Task `FINISHED`、8 张表 snapshot readback 全匹配。R415 已闭合 main/test Artifact `trino-484-xduckdb-iceberg`，ID `16483579558`，ZIP SHA256 `c5ef99effceeb96cfb1d57cfbfe9b8a365fffa02d4c97bb45298248f65710f34` 与页面 digest 一致；包内 `worker_source_commit=48b21a7...`、`worker_source_dirty=false`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory、post-load、JDBC / S3 Iceberg 差分均有证据。因此 Run91 / `48b21a7` 公开 CI / 三件 Artifact 内容层为 `PASS_LIMITED_SCOPE`；final image SBOM/Grype、formal VEX / security acceptance 和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。） |
| XDuckDB 上一闭合远端 HEAD / Run90 | `main@796dbda2a4a8c6ef059af8e6386e9ce4c637d42b`（`Document R384 docs gate closeout`；R387/R399 曾读回本地 `HEAD` 与 `origin/main` 一致。R398 读到该基线对应 Run90 [`48695946374`](https://github.com/enjay-s/XDuckDB/actions/runs/48695946374) 为 `Success`，`supply-chain`、`java-reference`、`native-compose` 与 `test` 均终态成功，reference、native-compose 与 main/test 三件 Artifact 内容已闭合。`796dbda...` 精确公开 CI / Artifact 内容层为 `PASS_LIMITED_SCOPE`；R399 重新确认 final image SBOM/Grype、formal VEX / security acceptance 和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。） |
| Run90 Artifact 内容 | R392 刷新 reference Artifact：`trino-484-iceberg-reference` ID `16479635758` 已下载并校验 ZIP，SHA256 `e0e2942bd4e9204994ef7502beb5104a689899bbc2b8648b512b5ebc6523ad05`，包内 Trino `484` QueryId `20261211_021114_00007_rb4td` 的 `actual == expected == [["east", 3, 17], ["west", 2, 10]]`。R395 刷新 native-compose Artifact：`trino-484-xduckdb-native-compose` ID `16479639003` 已通过 artifact-id 入口下载并校验 ZIP，SHA256 `8e1de84a14b5f0afd78be03f92fea51703316a774f65a9f88ed178e0cc581235`，TPC-H SF1 q01–q22 `22/22 PASS`，native task `240/240 FINISHED`，8 表 snapshot readback 全匹配，写拒绝为 `PERMISSION_DENIED`。R398 刷新 main/test Artifact：`trino-484-xduckdb-iceberg` ID `16481241824` 已下载并校验 ZIP，SHA256 `8061e3f3e9affd6693799db57c3fd650bcfeb725017f4177ff321ea21e31c956`，包内 `worker_source_commit=796dbda...`、`worker_source_dirty=false`；tiny TPC-H `22/22 PASS` 且 Java/Native 各 `221` 个 Task 全 `FINISHED`，REST/S3 SF1 TPC-H `22/22 PASS` 且 Java/Native 各 `240` 个 Task 全 `FINISHED`，SF1 并发 `32/32 PASS` 且 `350` 个 Task 全 `FINISHED`，`query-memory` 与 `post-load` 均 `PASS`。这关闭 Run90 / `796dbda` 的公开 CI / Artifact 内容层；final image SBOM/Grype、formal VEX / security acceptance 和生产供应链准出仍为 `PARTIAL` / `NOT_RUN` / `BLOCKED_ENV`。 |
| XDuckDB 最近闭合 Run88 候选 | `main@5c18e2002e1528ffc94bcb33893354131bf3ad42`（`Document Run87 artifact closeout`；R365 读回本地 `HEAD` 与 `origin/main` 一致。R377 公开 HTML 快照显示 Run88 [`48679564595`](https://github.com/enjay-s/XDuckDB/actions/runs/48679564595) 已为 `Success`，Artifact 区显示三件。Run88 reference Artifact ID `16471033769`，ZIP SHA256 `94bb5d01ffdf4cb56c0f511ae764ceca42b6ccbc45873dc85addfc787a755e01`，QueryId `20261211_001410_00005_hpm9y` 行集一致。Run88 native-compose Artifact ID `16472481340`，页面 digest / ZIP SHA256 `c20f0f2520c096dcccfc9418b8e98bd6ea81a4d03957f8bcedb299c3068ba968`，TPC-H `22/22 PASS`、写拒绝 `PERMISSION_DENIED`、8 表 snapshot 回读和双 Worker runtime 指纹一致。Run88 main/test Artifact ID `16472806940`，页面 digest / ZIP SHA256 `37847acf7ac96026d26e9bde480574e3e352f65da3a6eebadb280f24032bf8fe`，包内 `worker_source_commit=5c18e2002e1528ffc94bcb33893354131bf3ad42`、`worker_source_dirty=false`、Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`；tiny TPC-H `22/22 PASS`、REST/S3 SF1 TPC-H `22/22 PASS`、SF1 并发 `32/32 PASS`，JDBC/S3 Iceberg 差分合同无行多重集或 LIMIT 合同 mismatch。Run88 公开 CI、三件 Artifact digest、ZIP 完整性和主链路内容层为 `PASS_LIMITED_SCOPE`。R378 复核 final image build/SBOM/Grype 仍为 `BLOCKED_ENV/NOT_RUN`：Docker daemon 不可用，隔离 `dockerd` 仍需 root，替代构建/镜像工具不可用；历史 localrun Syft/Grype 对 R377 三件 Artifact payload 扫描均为 packages `0`、matches `0`，但不覆盖最终镜像。R379/R381 曾确认本地 `src/plan/fragment.hpp` 与 `src/task/split_queue.hpp` 有非本轮源码 dirty；R387 已重新按当前 HEAD 的 Dockerfile build 输入核对，`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb` 当前 status/diff 为空，输入 dirty blocker 改判为 `CLEAN_OBSERVED_FOR_DOCKERFILE_INPUTS`。R380 新增 final image 外部闭合 Runbook，要求在受控 Docker/rootless builder 环境中以干净候选 SHA 构建最终镜像并保存 image identity、SBOM、Grype JSON、checksum、漏洞分诊和同一镜像运行回读；Runbook 状态为 `READY_TO_EXECUTE_EXTERNALLY`，不代表已执行扫描。R382 只读审计发布治理：仓内 CODEOWNERS、模板和 CI workflow 存在，但 GitHub branch/protection/rulesets API 因匿名 rate limit 返回 403，平台强制保护未验证，发布治理为 `PARTIAL_WITH_PLATFORM_UNVERIFIED`。企业生产供应链和跨主机验收仍为 `PARTIAL`。） |
| Run83 reference Artifact | ID `16452705029`；ZIP SHA256 `424638d1a94c573038f1212db1538803ba3c085f1c21e25165ca65410953c90b` |
| Run83 main Artifact | ID `16454037636`；ZIP SHA256 `d26e20c7afae06344a4e2d2f985be40a2fc9a345115673637c137102c853f0a0`；包内 `worker_source_dirty=false` |
| Run83 native-compose Artifact | ID `16453751508`；ZIP SHA256 `8d45ea2261e95b155a921584a39f51b63ba644f111d4035d69a5a75c6104136a` |
| 当前镜像扫描环境 | R416 重新确认当前 PATH 中 `syft`、`grype` 不可用，默认 Docker daemon 不可连接，`docker buildx ls` default builder 为 `error`，`podman/buildah/nerdctl/skopeo/buildctl/rootlesskit/buildkitd` 均不在 PATH。因此最终镜像 build、digest、SBOM/Grype 和同镜像运行回读继续为 `BLOCKED_ENV/NOT_RUN`。`test/detail/duckworker/2026-12-11-r416-final-image-platform-recheck-after-run91/summary.md`（R416 证据，Codex 根工作区证据） |
| final image 外部闭合合同 | `test/detail/duckworker/2026-12-11-r380-final-image-runbook-plan/analysis/final-image-runbook.md`（R380 固化 Runbook，Codex 根工作区证据）：干净候选 SHA、Docker build 输入 clean、final image digest、SPDX/CycloneDX SBOM、Grype JSON、工具/DB 版本、checksum、同镜像运行回读和安全 owner 分诊必须同时闭合 |
| final image 输入审计 | R399 重新核对 Dockerfile build 输入 `Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb`，当前 `git status --porcelain` 与 `git diff --stat` 均为空；本地 final image 输入维持 `CLEAN_OBSERVED_FOR_DOCKERFILE_INPUTS`。该结论只覆盖当前观测点的构建输入，不关闭 Docker daemon、final image SBOM/Grype 或安全 owner 准出缺口 |
| R406 source input drift boundary | R405 后置状态核对发现当前工作树 Dockerfile `src/` 输入范围已有 4 个 comment-only dirty header：`src/server/trino_node.hpp`、`src/task/bigint_join.hpp`、`src/task/scan_aggregation_pipeline.hpp`、`src/task/scan_task.hpp`。R399/R404 的 clean input 结论只代表历史观测点；直接从当前工作树构建 final image 为 `NO_GO/SOURCE_INPUT_DIRTY`。后续必须先收口 dirty 并触发新精确 SHA CI / Artifact，或从干净 `796dbda...` checkout / source archive 构建并在 builder 上重查输入。`test/detail/duckworker/2026-12-11-r406-source-input-drift-boundary/summary.md`（R406 证据，Codex 根工作区证据） |
| R407 source comment token audit | R407 使用仓内 `tests/comment_token_audit.py` 证明 4 个 dirty header 相对 `HEAD` 注释剥离后的 token 流等价，4 项全部 `PASS`。该项只证明 dirty 为 comment-only，不证明 source clean；直接从当前工作树构建 final image 仍为 `NO_GO/SOURCE_INPUT_DIRTY`。`test/detail/duckworker/2026-12-11-r407-source-comment-token-audit/summary.md`（R407 证据，Codex 根工作区证据） |
| R408 current worktree candidate audit | R408 复核当前本地 worktree，确认它已是包含 source、workflow、tests、docs 和未跟踪测试脚本的更宽未提交候选，而不只是 4 个 comment-only header。`796dbda...` / Run90 仍可作为 clean remote candidate；当前 worktree 不能继承 Run90 供应链或 CI 准出。若采用当前 worktree，必须提交成新 SHA 并触发新 CI / Artifact；若继续以 `796dbda...` 构建 final image，必须从 clean checkout / source archive 构建并重查 Dockerfile inputs。`test/detail/duckworker/2026-12-11-r408-current-worktree-enterprise-candidate-audit/summary.md`（R408 证据，Codex 根工作区证据） |
| R409 current head Run91 verified wait | R409 确认 R408 的宽未提交候选已经提交并推送为 `48b21a7`，当前核心 source/workflow/tests/build inputs clean，只剩三份仓内 docs dirty 和历史 `test/` 未跟踪证据。Run91 仍 `In progress`，只有 reference Artifact 页面可见且尚未内容复算；最新 HEAD 供应链状态为 `PARTIAL/RUNNING`，不能继承 Run90 / `796dbda...` 的 Artifact 闭合。下一步必须等待 Run91 终态并下载复算三件 Artifact，再进入 final image / SBOM / Grype。`test/detail/duckworker/2026-12-11-r409-current-head-48b21a7-run91-verified-wait/summary.md`（R409 证据，Codex 根工作区证据） |
| R410 Run91 reference Artifact 内容闭合 | R410 下载并校验 Run91 reference Artifact `16483781161`：ZIP `81210` bytes，SHA256 `d0c86758ce10bded6f0d6cb73c11b6346d332619c6a5d3261cddc5c589e3a270` 与页面 digest 一致，`unzip -t` PASS；`result.json` 行集一致。该项只覆盖 Java reference 查询，不覆盖 native-compose、main/test、final image 或生产部署输入。`test/detail/duckworker/2026-12-11-r410-run91-reference-artifact-content/summary.md`（R410 证据，Codex 根工作区证据） |
| R411 Run91 step-level verified wait | R411 读回 Run91 顶层仍为 `In progress`；`native-compose` 仍在 step 4「从 Dockerfile 构建并验证双 Worker Compose」，`test` 仍在 step 4「编译」，两个 upload-artifact 均未开始。reference Artifact 仍可下载且 digest 一致；native-compose 与 main/test Artifact 名称入口仍 HTTP `404`。GitHub anonymous core 仍 `remaining=0`，平台保护仍不能读回。`test/detail/duckworker/2026-12-11-r411-run91-step-level-verified-wait/summary.md`（R411 证据，Codex 根工作区证据） |
| R413 Run91 takeover verified wait | R413 读回 Run91 顶层仍为 `In progress`；`native-compose` 仍在 step 4「从 Dockerfile 构建并验证双 Worker Compose」，`test` 已推进到 step 12「REST/S3、HTTPS 交换与 Worker 恢复」。Run 页面仍只显示 reference Artifact，native-compose 与 main/test Artifact 未出现；因此最新 HEAD 仍为 `PARTIAL/RUNNING_WITH_REFERENCE_ARTIFACT_CONTENT_VERIFIED_AND_TEST_PROGRESS_TO_REST_S3_RECOVERY`。`test/detail/duckworker/2026-12-11-r413-run91-takeover/summary.md`（R413 证据，Codex 根工作区证据） |
| R414 Run91 native-compose Artifact 内容闭合 | R414 下载并校验 Run91 native-compose Artifact `16485100413`：ZIP `257346` bytes，SHA256 `9ad0c719e9d6ddb505699aca1b125ff4a992b2deb0370ffd72b42a9a823803c5` 与页面 digest 一致，`unzip -t` PASS；包内 TPC-H SF1 q01–q22 `22/22 PASS`，native demo `6/6` Task `FINISHED`，8 张表 snapshot readback 全匹配。该项只覆盖 native-compose Artifact，不覆盖 main/test Artifact、final image 或生产部署输入。`test/detail/duckworker/2026-12-11-r414-run91-native-artifact-content/summary.md`（R414 证据，Codex 根工作区证据） |
| R415 Run91 main/test Artifact 内容闭合 | R415 下载并校验 Run91 main/test Artifact `16483579558`：ZIP `571955` bytes，SHA256 `c5ef99effceeb96cfb1d57cfbfe9b8a365fffa02d4c97bb45298248f65710f34` 与页面 digest 一致，`unzip -t` PASS；包内 `worker_source_commit=48b21a7...`、`worker_source_dirty=false`，tiny TPC-H `22/22 PASS`，REST/S3 SF1 TPC-H `22/22 PASS`，SF1 并发 `32/32 PASS`，query-memory、post-load、JDBC / S3 Iceberg 差分均有证据。该项关闭当前 HEAD 公开 CI / Artifact 内容层，不覆盖 final image 或生产供应链准出。`test/detail/duckworker/2026-12-11-r415-run91-main-artifact-content/summary.md`（R415 证据，Codex 根工作区证据） |
| R416 Run91 后 final image / 平台保护复查 | R416 在 Run91 内容层闭合后复查 final image 与平台保护：当前 `HEAD` / `origin/main` 仍为 `48b21a7...`，Dockerfile / workflow / tests / docs capability/comment-contracts 等 build/governance inputs 的 status 与 diff-stat 均无输出，状态 `CLEAN_OBSERVED_FOR_BUILD_INPUTS`。但 Docker daemon 不可连接，buildx default builder 为 `error`，`podman/buildah/nerdctl/skopeo/syft/grype/buildctl/rootlesskit/buildkitd` 不在 PATH；final image build、digest、SBOM、Grype 和同镜像运行回读仍 `BLOCKED_ENV/NOT_RUN`。GitHub API core `remaining=0`，branch protection 与 rulesets 端点 HTTP `403` / rate limit exceeded，平台保护仍 `NOT_VERIFIED` / `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。`test/detail/duckworker/2026-12-11-r416-final-image-platform-recheck-after-run91/summary.md`（R416 证据，Codex 根工作区证据） |
| R439 Run93 后 final image / 平台保护复查 | `test/detail/duckworker/2026-12-11-r439-run93-final-image-platform-recheck/summary.md`（R439 证据，Codex 根工作区证据）：当前 `f0d0de3` 的 Dockerfile 构建输入与 workflow/tests 未观察到 dirty，仅三份仓内 docs modified；Docker client 存在但 daemon 不可连接，buildx default builder 为 `error`，`syft`、`grype` 与替代 builder/registry 工具均不在 PATH；GitHub API core remaining 为 `0`，repo、branch、branch protection 与 rulesets 端点均 HTTP `403` rate-limit。final image build/digest/SBOM/Grype/运行回读仍 `BLOCKED_ENV/NOT_RUN`，发布治理仍 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`。 |
| R440 current HEAD / Run94 候选 build-input Syft/Grype | `test/detail/duckworker/2026-12-11-r440-run93-build-input-staged-sbom-grype/summary.md`（R440 证据，Codex 根工作区证据）：目录名保留历史 `run93` 标签，但实际绑定 `abeb8e3316faae184d99a9ce1ff9d55646e03d85` / Run94 候选。staging 只复制 Dockerfile copied inputs，Syft artifacts `85`，Grype matches `0`，Syft/Grype exit 均为 `0`，状态 `PASS_LIMITED_SCOPE`；不覆盖 Ubuntu base image、apt package filesystem、编译输出 binary、`libduckdb.so`、`httpfs.duckdb_extension` 或 final runtime layer。 |
| R441 Run94 reference Artifact 内容闭合 | `test/detail/duckworker/2026-12-11-r441-run94-verified-wait/summary.md`（R441 证据，Codex 根工作区证据）：Run94 仍 `RUNNING/PARTIAL`，只闭合 reference Artifact ID `16489765048`；native-compose、main/test、final image、正式 VEX、安全 owner acceptance、平台保护、cross-host validation 和 production canary 仍未闭合。 |
| R442 Run94 step-level verified wait | `test/detail/duckworker/2026-12-11-r442-run94-step-level-verified-wait/summary.md`（R442 证据，Codex 根工作区证据）：`supply-chain` 与 `java-reference` job 已成功，`test` 与 `native-compose` 仍运行且尚未上传 native/main Artifact；企业级整体仍 `PARTIAL`。 |
| R447 Run94 main/test Artifact 内容闭合 | `test/detail/duckworker/2026-12-11-r447-run94-main-artifact-content/summary.md`（R447 证据，Codex 根工作区证据）：Artifact `16490522251` ZIP SHA256 `2d25f4173a40265a25123a4c0a79419cb203c315af45276b3f5d3f07d0826144` 与页面 digest 一致，`unzip -t` PASS；identity 绑定 `abeb8e3316faae184d99a9ce1ff9d55646e03d85` / dirty false / Trino `e2d50bb733e193607c44be84ad80ce2430ba1d01`；tiny/SF1 TPC-H 各 22/22，并发 32/32，query-memory、post-load、8/8 snapshot 和 JDBC/S3 差分通过。该项关闭 Run94 主 Artifact 内容层，不替代 final image 或生产准出。 |
| R448 Run94 后 final image / 平台保护复查 | `test/detail/duckworker/2026-12-11-r448-run94-final-image-platform-recheck/summary.md`（R448 证据，Codex 根工作区证据）：当前 `abeb8e3` 的 Dockerfile / build / workflow / tests 输入选择性 clean；但 Docker daemon 不可连接，`syft/grype` 与替代 builder 工具不在 PATH；GitHub branch protection / rulesets / workflows 端点因 anonymous rate limit 返回 HTTP `403`。final image build/digest/SBOM/Grype/运行回读仍 `BLOCKED_ENV/NOT_RUN`，发布治理仍 `PARTIAL_WITH_PLATFORM_RATE_LIMITED`，production canary 仍 `NO_GO/PARTIAL/NOT_RUN`。 |
| R417 本地 docs-only HEAD 身份漂移 | R417 复查发现本地 `main@1375273` 已 ahead `origin/main@48b21a7` 1 个提交；该提交只修改三份仓内 docs，Dockerfile 实际 COPY 输入与 workflow/tests 相对 Run91 远端 SHA 无差异。Run91 仍证明远端 `48b21a7` 内容层；本地 `1375273` 远端 CI / Artifact 仍 `NOT_RUN`。`test/detail/duckworker/2026-12-11-r417-local-doc-head-identity-drift/summary.md`（R417 证据，Codex 根工作区证据） |
| R418 远端 `1375273` / Run92 读回复查 | R418 复查确认 `HEAD == origin/main == refs/heads/main == 1375273`，不再是本地 ahead；`1375273` 相对 `48b21a7` 只改三份仓内 docs，构建/workflow/tests 输入选择性 diff 退出码为 0。Run92 已触发但公开页面仍为 `currently running`，REST API 受匿名 rate limit 阻塞；当前 `1375273` 仍为 `RUNNING/NOT_CLOSED`，最近闭合内容证据仍是 Run91 / `48b21a7`。`test/detail/duckworker/2026-12-11-r418-remote-1375273-run92-readback/summary.md`（R418 证据，Codex 根工作区证据） |
| R419 Run92 reference Artifact 内容闭合 | R419 下载并校验 Run92 reference Artifact `16484339683`：ZIP `74705` bytes，SHA256 `62151ddfab210254ebb01dc812cddcd507555e18bbb58f52109c23babdba3bf8` 与页面 digest 一致，`unzip -t` PASS；`result.json` 绑定 Trino `484`、QueryId `20261211_040312_00005_79g29`，行集一致。该项只覆盖 reference Artifact，不覆盖 Run92 终态、native/main Artifact、final image 或生产部署输入。`test/detail/duckworker/2026-12-11-r419-run92-reference-artifact-content/summary.md`（R419 证据，Codex 根工作区证据） |
| R420 Run92 verified wait | R420 两次轮询 Run92，reference Artifact 仍为 ID `16484339683`，native-compose 与 main/test Artifact 仍未出现；checks 页面能看到 `native-compose` 与 `test` 仍处于 `In progress` 视图。因此 Run92 整体仍 `RUNNING/PARTIAL`，当前 `1375273` 的 native/main 内容层仍 `NOT_RUN`。`test/detail/duckworker/2026-12-11-r420-run92-verified-wait-no-new-artifacts/summary.md`（R420 证据，Codex 根工作区证据） |
| R421 Run92 supply-chain 失败 | R421 读回 Run92 的 `supply-chain` job `149731222884` 已失败，`java-reference` 与 `native-compose` 成功，`test` 仍在运行；Artifact 区已有 reference 与 native-compose 两件，主链路 Artifact 仍未出现。前序失败日志显示 docs contract audit 在 GitHub 独立 checkout 中把 `test/detail/duckworker/...` 等工作区外证据链接判为断链，导致 `UNIT_EXIT=1`、`DOCS_CONTRACT_EXIT=1`；R422 可移植性修复候选已在本地完成并通过独立归档 Gate，精确提交与新 Run 待推送读回。因此当前 `1375273` 公开 CI 改判 `FAIL_PARTIAL_SUPPLY_CHAIN_FAILED_RUNTIME_TEST_STILL_RUNNING`。`test/detail/duckworker/2026-12-11-r421-run92-supply-chain-failed-runtime-still-running/summary.md`（R421 证据，Codex 根工作区证据） |
| R422 Run92 native-compose Artifact 内容闭合 | R422 下载并校验 Run92 native-compose Artifact `16486203433`：ZIP SHA256 `df73afcc08c02cb2ada3b4fa89540800cf3ad4bc0000b28fb1d22226c4955474` 与页面 digest 一致，`unzip -t` PASS；包内 TPC-H SF1 q01–q22 `22/22 PASS`，递归状态 `FINISHED=755`，8 张表 snapshot readback 匹配，写拒绝为 `PERMISSION_DENIED`。该项只覆盖失败 Run 中的 native-compose runtime 证据，不覆盖 supply-chain、main/test Artifact、final image 或生产部署输入。`test/detail/duckworker/2026-12-11-r422-run92-native-artifact-after-supply-failure/summary.md`（R422 证据，Codex 根工作区证据） |
| Dockerfile copied input staged scan | R404 修正 R403 误包含 `test/localrun` 的范围问题，用 staging 目录只复制 Dockerfile 实际 `COPY` 输入：`Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb/`，并排除 DuckDB `.git` 与 `build`。staging file count `16887`，Syft artifacts `85`，Grype matches `0`，状态 `PASS_LIMITED_SCOPE`。该项不覆盖 Ubuntu base image、apt package filesystem、编译输出 binary、`libduckdb.so`、`httpfs.duckdb_extension` 或 final runtime layer。`test/detail/duckworker/2026-12-11-r404-dockerfile-build-input-staged-sbom-grype/summary.md`（R404 证据，Codex 根工作区证据） |
| 当前 Run90 Artifact payload 扫描 | R402 复用 R322 固定工具 `syft v1.57.2`、`grype v0.104.1` 和 valid Grype DB `v6.1.10`，扫描当前 Run90 三件 Artifact payload；`main`、`native`、`reference` 的 Syft artifacts 均为 `0`，Grype matches 均为 `0`。状态为 `PASS_LIMITED_SCOPE`，仅覆盖 Artifact 内部 JSON/JSONL/log/摘要 payload，不替代 final image SBOM/Grype。`test/detail/duckworker/2026-12-11-r402-run90-artifact-payload-scan/summary.md`（R402 证据，Codex 根工作区证据） |
| 安全 / 漏洞 owner action matrix | `test/detail/duckworker/2026-12-11-r383-security-owner-action-matrix/owner-action-matrix.tsv`（R383 合流 R61/R62、R65/R66、R238/R239、R378/R380 与 R382 证据，形成 owner-action-matrix.tsv，Codex 根工作区证据）。矩阵状态为 `READY_FOR_OWNER_REVIEW`；formal VEX / security acceptance 仍 `NOT_RUN`，Trino 484 runtime findings 仍 `PARTIAL_WITH_FINDINGS`，final image build/SBOM/Grype 仍 `BLOCKED_ENV/NOT_RUN`。 |
| 安全 owner 接受输入包 | `test/detail/duckworker/2026-12-11-r405-security-owner-acceptance-package/security-owner-acceptance-checklist.tsv`（R405 合流当前 Run90 / `796dbda...` 的公开 CI / Artifact、R399 final image 环境复核、R400/R405 GitHub API 限流读回、R401 production canary Go/No-Go、R402 Artifact payload scan、R404 Dockerfile copied input scan 与 R383 owner matrix，形成 security-owner-acceptance-checklist.tsv，Codex 根工作区证据）。该包只用于 owner 审阅输入，不生成正式 VEX、不替安全 owner 接受风险；security owner acceptance 仍 `NOT_ACCEPTED`，production canary 仍 `NO_GO/PARTIAL`。 |
| 发布治理平台读回 | R400 重新读回 GitHub 平台保护端点：匿名 API core remaining 为 `0`，repo、branch、branch protection、rulesets 和 workflows 端点均返回 rate-limit message，不是有效平台配置。仓内 CODEOWNERS、PR/Issue 模板、SECURITY/CONTRIBUTING 和 workflow 仅为 `PRESENT_CONTRACT_ONLY`，发布治理仍为 `PARTIAL_WITH_PLATFORM_UNVERIFIED`。`test/detail/duckworker/2026-12-11-r400-platform-protection-recheck/summary.md`（R400 证据，Codex 根工作区证据） |
| Production canary Go / No-Go | R401 把 canary 前置刷新到当前 Run90 / `796dbda...`：公开 CI / Artifact 内容层和当前 Dockerfile build input cleanliness 均为 `GO_LIMITED_SCOPE`；final image identity、final image SBOM/Grype、formal VEX / security owner acceptance、平台保护、跨主机验证、canary 目标、生产观测阈值、回滚演练和 canary execution 仍为 `NO_GO`，production canary 继续 `NO_GO/PARTIAL`。`test/detail/duckworker/2026-12-11-r401-production-canary-go-no-go-refresh/summary.md`（R401 证据，Codex 根工作区证据） |
| XDuckDB 前一远端 / Run74 绑定身份 | `main@b4ffd4bf99c1d494c1e51e8606675b16fd7a4a73` |
| XDuckDB 已推送且通过 Run72 三件 Artifact 校验的身份 | `main@5fdd5c63e98159f4d77ad8997d82c049755bfc48` |
| SeaweedFS pin 落地身份 | `main@debdbb36af26c63701809694ecd47d92bb9a8238`，已包含在当前 `b7302c1` 历史中 |
| Trino 协议和测试基线 | `484@e2d50bb733e193607c44be84ad80ce2430ba1d01` |
| DuckDB 子模块 | `v2.0.0@d54cbbe3df17e8e5ce68312f483b4155836112aa` |
| Docker base image | `ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2` |

R423 继续只读轮询 Run92，确认 `supply-chain` 仍 failed，`java-reference` 与 `native-compose` 仍成功，`test` job `149731222929` 仍 `currently running`，`trino-484-xduckdb-iceberg` 主链路 Artifact 仍未出现。该项只关闭一次等待证据，不改变 Run92 已失败和主链路 Artifact 未闭合事实。证据入口为 `test/detail/duckworker/2026-12-11-r423-run92-test-still-running-no-main-artifact/summary.md`。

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
| 容器漏洞扫描 | `PASS_LIMITED_SCOPE_CRITICAL_HIGH_GATE_EXECUTED` | R662 已从 Run155 下载并复核 `trino-484-xduckdb-final-image-supply-chain` Artifact：image identity、image ID、Artifact 内 image tar SHA256、容器内 worker/libduckdb/httpfs 指纹、Syft SPDX SBOM、Grype JSON 和 checksum 均已读回；Grype Critical `0`、High `0`、Medium `60`、Low `7`、Negligible `2`，唯一漏洞 ID `37`，`not-fixed=52`、`wont-fix=17`。Run155 已实际执行 Critical/High 阻断脚本并成功，R662 复跑 gate PASS，七项包内 checksum 全部 `OK`；SPDX 记录 95 packages、2402 files、2915 relationships，其中 84 个 package 为 `NOASSERTION` license。Run154 的同类结果保留为相邻基线，不能迁移到 Run155。Medium/Low 与许可证裁决仍需安全 owner 分诊、VEX 或风险接受。Run153/Run152/Run151/Run150/Run149/Run148/Run147/Run146/Run145/Run144/Run143/Run142/Run141/Run140/Run139/Run138/Run137/Run136/Run135/Run134/Run133/Run130/Run129/Run128/Run127/Run126/Run125/Run124/Run123/Run122/Run121/Run120/Run119/Run118/Run117/Run116/Run114/Run110/Run109/Run108/Run107 的同类结果保留为历史相邻基线。 |
| Dockerfile build input 扫描 | `PASS_LIMITED_SCOPE` | R404 对当前 `796dbda...` 的 Dockerfile copied inputs 建 staging 目录并执行 Syft/Grype，Syft artifacts `85`、Grype matches `0`。R403 曾误包含 `test/localrun`，已由 R404 取代。该项只证明源码 / 构建输入层，不覆盖 final image 或运行时 filesystem。 |
| Artifact payload 扫描 | `PASS_LIMITED_SCOPE` | R402 对当前 Run90 / `796dbda...` 三件 artifact payload 执行 Syft/Grype：`main`、`native`、`reference` 的 Syft artifacts 均为 `0`，Grype matches 均为 `0`。该项只覆盖 artifact 内部 JSON/JSONL/日志/运行摘要 payload，不覆盖最终镜像、基础镜像、apt 包、完整 Trino server runtime、SeaweedFS fixture image 或生产部署输入。 |
| 依赖漏洞扫描 | `PARTIAL_WITH_FINDINGS` | R61 已用 `grype v0.104.1` 和官方 DB `v6.1.10` 扫描源码目录 Syft SBOM 与本地 CI 依赖 Syft SBOM。源码、SQLite JDBC 和 DuckDB `httpfs` 为 0 命中；Trino server 484 有 310 个 matches（Critical 20 / High 223），SeaweedFS `weed` 4.25 有 135 个 matches（Critical 13 / High 84）。R62 已把 445 个 matches 去重为 207 个唯一 target/package/version/vulnerability/fix 组合；Critical/High 唯一组合 150 个，其中 148 个有 fix version，2 个无 fix version。R65 已只读下载 SeaweedFS 4.57 release asset，并对候选 `weed` 二进制生成 Syft/SPDX/CycloneDX SBOM 与 Grype 复扫；结果为 1 个 Unknown finding，Critical/High/Medium/Low 均为 0。SeaweedFS 4.57 pin 已由 `debdbb3` 提交并进入 Run72 的三件 Artifact 校验；Run72 验证了功能和 Artifact 内容，但最终镜像层 SBOM/Grype 仍未闭合。R238 对固定 Trino 484 runtime 输入补充 security owner 裁决矩阵：`309` matches、`71` 个唯一组合，Critical `20`、High `222`、Medium `65`、Low `2`；主要集中在 Go `stdlib go1.26.5`、`golang.org/x/text`、Jackson、Guava、Jetty、MariaDB driver 和 `commons-lang`。R239 进一步提供 VEX-ready 裁决输入，逐包列出 observed location、可接受解决路径、进入 `not_affected` / `fixed` / `accepted` 前必须补的证据，以及不能用 Run72 功能 PASS 或 CI 路径假设替代的短路判断。Trino server findings 属于 Coordinator/Java Worker 发行包输入，当前拓扑仍依赖 Trino Coordinator，不能判为无关；SeaweedFS `weed` 属于 REST/S3 fixture、CI 和 demo object store，生产是否受影响取决于是否交付或复用该组件。仍需对最终镜像和生产部署输入扫描，并对这些发现做升级、误报/可利用性分诊、安全 owner 接受或 VEX。 |
| 供应链签名和 provenance | `NOT_RUN` | 验证 release asset provenance、cosign/sigstore 或 SLSA provenance；当前只固定 digest，不证明来源签名。 |
| 法律审查 | `NOT_RUN` | 由项目 owner 或法律/合规 owner 对再分发范围做人工确认。 |

## R383 安全 / 漏洞 owner action matrix

R383 合流 R61/R62 原始 Grype 与去重分诊、R65/R66 SeaweedFS 4.57 扫描和 pin、R238/R239 Trino 484 security owner / VEX-ready 输入、R378/R380 final image 阻塞与 runbook，以及 R382 发布治理审计，生成 `test/detail/duckworker/2026-12-11-r383-security-owner-action-matrix/owner-action-matrix.tsv`。

该矩阵只关闭“安全 owner 后续动作不清晰”的缺口，不生成正式 VEX、不替 security owner 接受风险，也不把 Run88 功能 PASS、Artifact digest 或 payload scan 写成企业安全准出。

| Owner | 当前状态 | 下一步证据 |
|---|---|---|
| Final image / supply-chain | `PASS_LIMITED_SCOPE_RUN158_GRYPE_GATE` | Run158 已在 GitHub Actions 生成并读回 final image digest、SBOM、Grype JSON、checksum 和同镜像 runtime fingerprints；Critical/High 为 `0`，Critical/High gate 已实际执行并由 R666 复跑。剩余 Medium/Low findings、84 个 `NOASSERTION` license package、Trino runtime findings、formal VEX/security acceptance、platform protection 和 production canary 仍未闭合。Run155 gate 只绑定 `e983a7f`，不能替代 Run158 证据。 |
| Source owner | `CLEAN_OBSERVED_FOR_DOCKERFILE_INPUTS` | R387 已在当前观测点确认 `Dockerfile`、`.dockerignore`、`CMakeLists.txt`、`cmake/`、`src/`、`third_party/duckdb` 无 status/diff 输出；后续正式构建前仍需在执行主机重新核对同一输入，并保证 final image 绑定干净候选 SHA。 |
| Trino runtime security | `PARTIAL_WITH_FINDINGS` | 升级 Trino、patch/rebuild runtime、证明不进入发布镜像 / 不可达，或出具 owner-signed VEX / 风险接受。 |
| Java plugin inventory | `UNDER_INVESTIGATION` | 核对 Iceberg/lakehouse、secrets、Ranger、MariaDB 等 plugin 是否进入生产部署包、是否启用及 classpath 是否可达。 |
| SeaweedFS fixture | `PARTIAL_REDUCED_RISK` | 明确只用于 CI/demo fixture 还是进入发布包/生产部署；若交付需复扫 fixture image 并分诊 Unknown finding。 |
| Security / compliance | `NOT_ACCEPTED` | 对无法升级或不可立即修复项给出正式 VEX、风险接受、到期时间、补救计划和回滚/下线条件。 |
| Release governance | `PARTIAL_WITH_PLATFORM_UNVERIFIED` | 用认证 GitHub API 或管理员视图归档 branch protection、required review、code-owner review、required checks 和 rulesets。 |

## R405 安全 owner 接受输入包

R405 将当前 Run90 / `796dbda2a4a8c6ef059af8e6386e9ce4c637d42b` 的可审材料和硬 `NO_GO` 项拆开，生成
`test/detail/duckworker/2026-12-11-r405-security-owner-acceptance-package/`。该包的作用是给 security /
compliance / release owner 审阅，不生成正式 VEX、不替任何 owner 接受风险。

| 层级 | 当前状态 |
|---|---|
| 当前 HEAD 公开 CI / Artifact 内容层 | `PASS_LIMITED_SCOPE` |
| Run90 Artifact payload Syft / Grype | `PASS_LIMITED_SCOPE` |
| Dockerfile copied build input staging Syft / Grype | `PASS_LIMITED_SCOPE` |
| Dockerfile build inputs clean observation | `GO_LIMITED_SCOPE` |
| final Docker image build / digest | `BLOCKED_ENV/NOT_RUN` |
| final image SBOM / Grype | `BLOCKED_ENV/NOT_RUN` |
| Trino 484 runtime vulnerability owner | `PARTIAL_WITH_FINDINGS` |
| formal VEX / security owner acceptance | `NOT_ACCEPTED` |
| release governance platform enforcement | `NO_GO/NOT_VERIFIED` |
| production canary | `NO_GO/PARTIAL` |
| enterprise overall | `PARTIAL` |

本轮 GitHub API 限额复查仍为 core `remaining=0`，因此 branch protection、rulesets、required checks、
required reviews、CODEOWNERS review、signed commits 和 bypass 限制仍不能用匿名 API 证明。要关闭
security owner acceptance，仍需 final image digest、final image SBOM / Grype、Trino runtime 分诊或 VEX、
正式风险接受、平台保护读回、生产部署输入扫描和明确回滚 / 下线条件。

## R406 source input drift boundary

R406 记录 R405 后置状态核对时出现的 source input drift：当前工作树 Dockerfile `src/` 输入范围已有 4 个
tracked header dirty，diff 仅显示中文合同注释新增，但这些文件仍会进入 Dockerfile build context。
因此 R399/R404 的 clean input 结论不能外推到当前工作树 final image 构建；直接从当前工作树构建 final
image 为 `NO_GO/SOURCE_INPUT_DIRTY`。后续需要先把 comment-only dirty 归属、提交并触发新精确 SHA
CI / Artifact，或在受控 builder 中从干净 `796dbda2a4a8c6ef059af8e6386e9ce4c637d42b` source 构建并重新核对
Dockerfile inputs。

## R407 source comment token audit

R407 使用仓内 `tests/comment_token_audit.py` 比较 `HEAD` 与当前工作树版本，证明 R406 的 4 个 dirty
header 在移除注释和空白后的 token 流等价。`src/server/trino_node.hpp`、`src/task/bigint_join.hpp`、
`src/task/scan_aggregation_pipeline.hpp` 和 `src/task/scan_task.hpp` 全部 `PASS`。该证据降低了 dirty 的
行为风险分类，但不改变供应链准出：这些文件仍是 tracked dirty 且属于 Dockerfile `src/` 输入，直接从当前
工作树构建 final image 仍为 `NO_GO/SOURCE_INPUT_DIRTY`。

## R408 current worktree enterprise candidate audit

R408 复核当前本地 worktree 后，将企业候选拆成两条身份路径。干净远端候选仍是
`796dbda2a4a8c6ef059af8e6386e9ce4c637d42b`，Run90 公开 CI / 三件 Artifact 内容层已闭合为
`PASS_LIMITED_SCOPE`。但当前 worktree 已有 `22` 条 porcelain 状态，包括 4 个 Dockerfile `src/`
输入 dirty header、`.github/workflows/build.yml`、测试审计脚本、根 Markdown、仓内 docs 和 4 个未跟踪
测试脚本。该 worktree 作为新候选时，与 Run90 身份不一致，不能继承 Run90 供应链或 CI 准出。

供应链后续必须二选一：要么从 clean `796dbda...` checkout / source archive 在受控 builder 构建 final
image，并在 builder 上重新核对 Dockerfile inputs；要么先把当前 worktree 的 source / workflow / tests /
docs 改动按 owner 收口、提交、触发新精确 SHA CI / Artifact，再进入 final image / SBOM / Grype。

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
