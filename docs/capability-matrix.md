# DuckWorker 计划能力矩阵

本矩阵按当前源码列出 Trino 484 `PlanFragment` 到 DuckWorker 执行模型的能力边界。它回答“哪些表达式、函数、运算符、类型和算子已绑定”，不把 TPC-H 通过或代码中存在分支直接等同于所有输入组合都已完成生产验收。

能力是否可执行仍取决于具体 Fragment 的节点组合、符号布局、分区方式、函数签名、阶段和运行开关。评估新 SQL 时应先取得原版 Trino 484 的 `EXPLAIN (TYPE DISTRIBUTED)` 与真实 TaskUpdate，再用本矩阵定位绑定层。

## 判定口径

| 标记 | 含义 |
|---|---|
| 支持 | 当前源码有明确签名、布局和执行路径，且已有组件、差分或 CI 证据覆盖对应形态。 |
| 条件支持 | 只支持限定签名、类型、分区、帧或节点组合；超出条件会拒绝。 |
| 中间状态 | 不作为用户 SQL 或 Iceberg 物理类型支持，只用于 Trino 聚合状态、Block 或协议兼容。 |
| 拒绝 | 当前绑定层显式抛出错误或登记为 `XDuckDBUnsupportedFragment`。 |
| 未验证生产 | 本地、CI 或单宿主证据不能替代跨主机、真实生产 Catalog、长稳和等资源性能验收。 |

注册模式下，已识别但未实现的 Fragment 通常登记为 `FAILED` Task，并返回 `REMOTE_TASK_ERROR` / `65542`。JSON、字段、凭据、输出缓冲和增量更新合同错误仍在 HTTP 层返回 `400`。本地回放模式会把计划绑定异常直接以 `400` 暴露。

## 数据类型

| Trino 逻辑类型 | Trino Page Block | Iceberg 物理扫描 | 计算与交换 | 边界 |
|---|---|---|---|---|
| `BOOLEAN` | `BIT_ARRAY` | 支持 | 支持比较、逻辑、过滤、分组、HASH、COUNT、`BOOL_OR` | 区分 TRUE、FALSE 和 NULL。 |
| `INTEGER` | `INT_ARRAY` | 支持 | 支持比较、投影、部分表达式和交换 | 与 `DATE` 共享物理 Block，但逻辑绑定不同。 |
| `BIGINT` | `LONG_ARRAY` | 支持 | 支持算术、比较、分组、Join、窗口、聚合和分区 | BIGINT 减法溢出会进入数值越界分类。 |
| `DATE` | `INT_ARRAY` | 支持 | 支持比较、`year(date)`、投影和交换 | 使用 epoch days；年份必须落在 DuckDB 有限日期范围内。 |
| `VARCHAR` | `VARIABLE_WIDTH` | 支持 | 支持比较、`LIKE`、`SUBSTRING`、分组、Join、投影和交换 | 保留 NULL、空串和 UTF-8 字符边界。 |
| `DECIMAL(p,s)`，`p <= 18` | `LONG_ARRAY` | 支持 | 支持精确算术、CAST、SUM、AVG 和交换 | 必须保留 precision/scale；溢出按异常分类。 |
| `DECIMAL(p,s)`，`p > 18` | `INT128_ARRAY` | 支持 `p <= 38` | 支持精确算术、CAST、SUM、AVG 和交换 | 使用 128 位补码和独立溢出进位。 |
| `VARBINARY` | `VARIABLE_WIDTH` | 不作为 Iceberg 物理扫描 | 条件支持 | 用于 DECIMAL SUM/AVG 的 PARTIAL 状态等协议中间数据。 |
| `TIMESTAMP`、`TIME`、`DOUBLE`、`REAL`、`JSON`、数组、Map、Row 等 | 按 Trino 对应 Block | 拒绝 | 未绑定 | 扩展前必须补齐逻辑类型、DuckDB 存储、Page 编码、HASH/比较和差分测试。 |

类型绑定入口为 [type/mapping.cpp](../src/plan/type/mapping.cpp)，Page 编解码入口为 [bigint_page.cpp](../src/protocol/bigint_page.cpp)。

## 表达式

| 表达式形态 | 状态 | 当前合同 | 源码 |
|---|---|---|---|
| 输入列引用 `reference` | 支持 | 按声明类型和输入符号精确绑定到通道；投影作用域可穿透连续 Project。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| 常量 `constant` | 支持 | 数值和 DECIMAL 解码为整数表示，VARCHAR 保留字符串，NULL 使用 monostate。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| `AND` / `OR` | 条件支持 | 至少 2 项、最多 32 项；实现 SQL 三值逻辑，`UNKNOWN` 不保留。 | [parser.cpp](../src/plan/expression/parser.cpp)、[evaluator.cpp](../src/engine/expression_evaluator.cpp) |
| `NOT` | 支持 | 仅绑定 `$not(boolean):boolean`。 | [scalar.cpp](../src/plan/function/scalar.cpp) |
| `IS NULL` | 支持 | 返回布尔值，NULL 输入结果为 TRUE。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| `IN` | 条件支持 | 1 至 256 个同类型值；支持 NULL 三值语义。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| `SEARCHED CASE` | 条件支持 | 0 至 32 个 WHEN 分支，必须有 default；条件和结果类型分别校验。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| `COALESCE` | 条件支持 | 2 至 32 个同类型操作数，返回第一个非 NULL 值。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| `CAST` | 条件支持 | 支持 INTEGER 到 BIGINT，以及整数/DECIMAL 到 DECIMAL；只接受 `CONVERT` kind。 | [parser.cpp](../src/plan/expression/parser.cpp) |
| `LIKE` / `NOT LIKE` | 条件支持 | 支持 VARCHAR 列、编译期 `LikePattern`、`%`、`_` 和单字节转义；可下推到扫描。 | [scalar.cpp](../src/plan/function/scalar.cpp)、[evaluator.cpp](../src/engine/expression_evaluator.cpp) |
| `SUBSTRING` | 条件支持 | 绑定 `substring(varchar(x),bigint,bigint):varchar(x)`，按 UTF-8 字符处理。 | [scalar.cpp](../src/plan/function/scalar.cpp) |
| `YEAR` | 条件支持 | 绑定 `year(date):bigint`，日期越界时失败。 | [scalar.cpp](../src/plan/function/scalar.cpp) |
| `LEAST` / `GREATEST` | 条件支持 | 当前只接受 1 至 32 个 BIGINT 参数；保留 Trino 的 NULL 传播和参数求值顺序。 | [scalar.cpp](../src/plan/function/scalar.cpp) |
| 递归深度和分支数量 | 有界 | 表达式深度上限 12，逻辑/CASE/COALESCE 参数有显式上限，畸形 JSON 不无限递归。 | [parser.cpp](../src/plan/expression/parser.cpp) |

## 运算符

| 运算符或函数 ID | 状态 | 类型与语义 |
|---|---|---|
| `$operator$equal` | 条件支持 | 同类型布尔、BIGINT、INTEGER/DATE、VARCHAR、BOOLEAN、DECIMAL 的相等比较。 |
| `$operator$less_than` | 条件支持 | 同类型可排序值比较；扫描可直接下推 BIGINT/DATE 两列比较。 |
| `$operator$less_than_or_equal` | 条件支持 | 同类型可排序值比较；扫描可直接下推 BIGINT/DATE 两列比较。 |
| `$operator$subtract(bigint,bigint)` | 支持 | BIGINT 精确减法，溢出抛错而不是回绕。 |
| `$operator$add(decimal,decimal)` | 条件支持 | 按 Trino 484 精度公式对齐 scale，结果限制到 `DECIMAL(38,s)`。 |
| `$operator$subtract(decimal,decimal)` | 条件支持 | 按 Trino 484 精度公式对齐 scale，结果限制到 `DECIMAL(38,s)`。 |
| `$operator$multiply(decimal,decimal)` | 条件支持 | 校验 Trino 结果精度和 scale reduction，乘法溢出或缩放过宽时拒绝。 |
| `$operator$divide(decimal,decimal)` | 条件支持 | 校验完整 Trino function ID、结果精度/scale 和位移；使用定点舍入。 |
| `$divide_round_to_scale(decimal,bigint)` | 条件支持 | 仅绑定 DECIMAL 与正 BIGINT scale，按 Trino 舍入规则计算。 |
| 未列出的 `$operator$...` | 拒绝 | 不做通用运算符注册表，避免静默采用错误语义。 |

运算符绑定见 [binary.cpp](../src/plan/operator/binary.cpp)，DECIMAL 定点算法见 [decimal.cpp](../src/engine/decimal.cpp)。

## 标量函数

当前没有完整 Trino 函数注册表，只绑定执行层已有精确实现的白名单签名。

| 函数 | 状态 | 精确签名或限制 |
|---|---|---|
| `$not` | 支持 | `$not(boolean):boolean`。 |
| `$like` | 条件支持 | `$like(varchar(x),likepattern):boolean`。 |
| `year` | 条件支持 | `year(date):bigint`。 |
| `substring` | 条件支持 | `substring(varchar(x),bigint,bigint):varchar(x)`。 |
| `least` / `greatest` | 条件支持 | 仅 BIGINT，参数数量 1 至 32。 |
| `$divide_round_to_scale` | 条件支持 | `$divide_round_to_scale(decimal(p,s),bigint):decimal(p,s)`。 |
| 比较和算术运算符 | 条件支持 | 经 `$operator$...` 精确签名绑定，见上节。 |
| 其他数学、字符串、日期、JSON、条件函数 | 拒绝 | 即使 DuckDB 有同名函数，也必须先验证 Trino 签名和语义后再加入白名单。 |

## 聚合函数

| 聚合 | 状态 | 签名和阶段边界 |
|---|---|---|
| `count()` | 支持 | `count():bigint`，参数数量为 0。 |
| `count(t)` | 条件支持 | `count<t>(t):bigint`；当前要求参数绑定到 symbol。 |
| `sum(bigint)` | 支持 | `sum(bigint):bigint`。 |
| `sum(decimal(p,s))` | 条件支持 | DECIMAL 精度 1 至 38；PARTIAL 状态使用 VARBINARY 和独立进位，FINAL 返回 DECIMAL。 |
| `avg(decimal(p,s))` | 条件支持 | `avg(decimal(p,s)):decimal(p,s)`；PARTIAL 状态包含总和、计数和进位。 |
| `bool_or(boolean)` | 支持 | `bool_or(boolean):boolean`。 |
| `min(t)` / `max(t)` | 条件支持 | 固定宽度可排序类型；VARCHAR 当前不走该聚合白名单。 |
| `DISTINCT`、`FILTER`、mask、`ORDER BY` | 拒绝 | 当前聚合调用不接受这些扩展修饰符；去重由独立分组键路径处理。 |
| 其他聚合函数 | 拒绝 | 包括 `avg(bigint)`、字符串聚合、方差、协方差、`array_agg` 等，需单独实现状态和合并。 |

聚合签名见 [aggregate.cpp](../src/plan/function/aggregate.cpp)，状态编解码见 [decimal_sum.cpp](../src/task/decimal_sum.cpp)。

## 窗口函数

| 窗口形态 | 状态 | 条件 |
|---|---|---|
| `row_number()` | 条件支持 | 无参数、返回 BIGINT；接受 `RANGE UNBOUNDED PRECEDING TO CURRENT ROW`，也接受整分区 `ROWS UNBOUNDED PRECEDING TO UNBOUNDED FOLLOWING`。 |
| `rank()` | 条件支持 | 无参数、返回 BIGINT；当前接受指定 RANGE 帧。 |
| `dense_rank()` | 条件支持 | 无参数、返回 BIGINT；当前接受指定 RANGE 帧。 |
| `count(boolean)` 整分区窗口 | 条件支持 | 用于集合运算重数计数，要求 BOOLEAN symbol 和整分区 ROWS 帧。 |
| 全局窗口 | 条件支持 | 空 `PARTITION BY` 必须由 SINGLE/GATHER 把完整分区送到当前 Task。 |
| 分区窗口 | 条件支持 | 分区键必须匹配 FIXED/HASH，输入必须收到完整分区。 |
| `lag`、`lead`、偏移帧、其他窗口函数 | 拒绝 | 不允许用不完整分区或近似帧语义执行。 |

窗口绑定见 [window.cpp](../src/plan/node/window.cpp)。

## 计划节点和算子

| 节点形态 | 状态 | 当前合同 |
|---|---|---|
| Iceberg `TableScan` | 支持 | Iceberg v2 Parquet、顶层字段 ID、split 半开范围、行组投影、位置删除和适用 schema/partition evolution。 |
| Filter / Project | 支持 | 表达式按输入布局绑定，支持扫描域下推和 residual 求值。 |
| 普通 `LIMIT` | 条件支持 | 支持扫描侧 PARTIAL LIMIT 和无序远端 GATHER 后的最终 LIMIT；`WITH TIES`、预排序 LIMIT 拒绝。 |
| Sort / TopN | 条件支持 | 支持 ASC/DESC 与 NULLS FIRST/LAST、无序 GATHER、匹配的本地排序和指定 TopN 链。 |
| 分区 Join | 条件支持 | 支持 INNER、LEFT、RIGHT、FULL，键类型相同并匹配 HASH 分区；支持指定剩余 `ON` 谓词。 |
| 广播 Join | 条件支持 | 支持广播 INNER、LEFT 和指定的零等值/标量/CROSS 形态；广播输入需封口。 |
| Semi/Anti Join | 条件支持 | 覆盖当前识别的广播 SemiJoin、`NOT` 和 `NOT IN` 形态；不做通用相关子查询。 |
| 分组聚合 | 支持 | 支持 PARTIAL/FINAL、分组键、指定聚合、常量行和多输入状态合并。 |
| DISTINCT | 条件支持 | 分组键去重和已验证的多级去重链；高基数窗口有固定重置/容量边界。 |
| Window | 条件支持 | 见窗口函数表。 |
| `UNION ALL` | 支持 | 多路输入按显式输出列映射合并。 |
| `UNION DISTINCT`、`INTERSECT DISTINCT`、`EXCEPT DISTINCT` | 条件支持 | 由 Trino 规划为聚合/去重形态，已用样本和 TPC-H 形态对账。 |
| `INTERSECT ALL`、`EXCEPT ALL` | 条件支持 | 绑定多路 HASH、整分区 `row_number()`、`count(boolean)` 和重数过滤形态。 |
| `AssignUniqueId` | 条件支持 | 仅绑定当前 Join/去重链需要的唯一 ID 形态。 |
| Dynamic Filter | 拒绝/关闭 | 部署配置关闭动态过滤；请求中的 `dynamicFilterDomains` 必须为空。 |
| Spooling、Exchange compression、HTTP/2 | 关闭/拒绝 | Compose 合同关闭这些特性；交换页按未压缩、未加密 Trino Page 处理。 |

节点入口见 [fragment.cpp](../src/plan/fragment.cpp) 和 [plan/node](../src/plan/node)。

## Exchange 与输出布局

| 合同 | 状态 | 边界 |
|---|---|---|
| `PARTITIONED` / FIXED HASH | 支持 | 最多 32 个输出分区；bucket-to-partition 必须映射到合法缓冲编号。 |
| `ARBITRARY` | 支持 | 共享队列由消费者按 token 领取，隐式 ACK 推进前缀。 |
| `BROADCAST` | 支持 | 每个消费者独立 token，共享页在所有未关闭消费者越过前缀后回收。 |
| Direct Exchange HTTP | 支持 | 校验 host:port 白名单、TLS、实例、token、响应头和 Page 布局。 |
| Direct Exchange HTTPS | 支持 | 三项 TLS 配置齐备时启用，CA 校验生产者和 Coordinator。 |
| ACK / DELETE buffer | 支持 | ACK 释放连续前缀；DELETE 关闭缓冲，Task 失败或取消时 abort/destroy。 |
| 压缩或加密 Exchange | 拒绝 | 当前合同使用未压缩、未加密 Page；HTTPS 只提供传输加密。 |

## 写入和其他 Connector

| 范围 | 状态 | 说明 |
|---|---|---|
| Iceberg v2 只读 DATA 表 | 支持 | 支持本地文件和固定 S3 前缀。 |
| DDL、DML、INSERT、DELETE、ALTER、CREATE | 拒绝 | 部署使用只读访问控制；写入操作返回 `PERMISSION_DENIED`。 |
| Equality delete | 拒绝 | TaskUpdate 解码要求 `equalityFieldIds` 为空；当前只接受 `POSITION_DELETES` Parquet 文件。 |
| Position delete | 支持 | 按原始文件路径和文件内绝对行号应用，存在删除文件数量和记录数上限。 |
| Iceberg v3 deletion vectors | 拒绝 | 当前不解析 deletion vector。 |
| ORC、Parquet 以外文件格式、HDFS、其他 Connector | 未支持 | 不把 DuckDB 可读取的格式视为 Trino/Iceberg 合同已支持。 |

## 证据使用边界

矩阵中的“支持”表示代码合同和已执行测试覆盖到该形态。当前完成三件 Artifact 闭合和 R280 行集语义复核的精确验证身份是 `main@4fdf909cfbeb292f64536d030976b99df498be18` 的公开 Run [48609912459](https://github.com/enjay-s/XDuckDB/actions/runs/48609912459)（Run number `76`）：顶层终态 `Success`，三个 Artifact 的页面 digest 与下载 ZIP SHA256 已逐项匹配，主 artifact 内部身份为 `worker_source_commit=4fdf909cfbeb292f64536d030976b99df498be18` 且 `worker_source_dirty=false`。

R301/R302 在 2026-12-11 03:39–03:50 CST 读回真实远端，当前远端 HEAD 为
`main@12a5d60951d9cd373000975e0673fe3eb3bf4b3b`。Run77
[`48620352904`](https://github.com/enjay-s/XDuckDB/actions/runs/48620352904) 与 Run78
[`48621690321`](https://github.com/enjay-s/XDuckDB/actions/runs/48621690321) 已整 Run Success，
R295 已校验三件 Artifact 的 digest/content，但这些结论分别绑定 `1e1b47d` 与 `ec4ca6a`，不能迁移到
当前 HEAD。Run79 [`48623722738`](https://github.com/enjay-s/XDuckDB/actions/runs/48623722738)
绑定 `b7302c1`，R301 已读回整 Run `completed/success`，并完成主链路 artifact
`16447781711` 的 digest/content 复核；tiny/SF1 TPC-H 均 `22/22 PASS`，并发 `32/32 PASS`，
JDBC/S3 差分 mismatch `0`。该身份已完成三件 Artifact 闭合，但不是当前 HEAD。Run80
[`48626674359`](https://github.com/enjay-s/XDuckDB/actions/runs/48626674359) 绑定前一 HEAD
`9edfa53`，R300 下载并校验 native-compose artifact `16449435124`，ZIP SHA256
`d00aee843cdf3c8778c3e9f119b738c73e555018965d2dafca88bfb9ea38f288` 与页面一致，包内 TPC-H
`22/22 PASS`、6/6 Task `FINISHED`、写拒绝和 8 表快照回读通过；03:50 CST Run80 仍为
`In progress`，`test` Job 和主链路 Artifact 未闭合。当前 HEAD `12a5d60` 的 Run81
[`48631923715`](https://github.com/enjay-s/XDuckDB/actions/runs/48631923715) 仍在运行，仅
reference artifact 完成局部校验，主链路和 native artifact 尚未出现，因此当前 HEAD 仍不能取得
完整 CI 或生产准出。
R300 已通过 Artifact ID `16449435124` 独立下载并复核同一 ZIP，本地 SHA256 与页面 digest 一致；
R299 的名称直探 404 是入口差异，不是 Artifact 缺失或内容失败。

`12a5d60` 相对 Run76 完整基线 `4fdf909` 的后续提交主要是文档、注释合同、清单和审计工具变化。
已有记录显示这些提交没有观察到 `src/`、`cmake/`、`CMakeLists.txt`、`Dockerfile`、`deploy/`、
`tests/` 或 `.github/workflows/build.yml` 的产品运行时变更，但文档提交仍会触发新的精确 SHA CI，
旧 SHA 的完整 PASS 不能迁移。Run79 的完整三件 Artifact 只绑定 `b7302c1`，Run80 native-compose
的 22/22 只绑定 `9edfa53` 和 Artifact `16449435124`，均不替代 Run81/`12a5d60`、最终镜像扫描或
生产验收。

Full artifact 内容校验覆盖 tiny TPC-H q01–q22 `22/22 PASS`、SF1 REST+S3 TPC-H q01–q22 `22/22 PASS`、SF1 并发 `32/32 PASS`、`query-memory=PASS`、post-load q06 `PASS`、JDBC/S3 Iceberg 差分、TLS 负向和 Worker-loss 恢复。R280 行集复核确认两组各 `20/20` 主查询叶节点行多重集通过，9 个顺序一致、11 个仅顺序不同。无 `ORDER BY` 的并列 `LIMIT` 用例满足 Runner 的行数、eligible 候选集合和 Native 返回子集合同；Java 与 Native 选择不同合法并列行时不判失败。Worker 恢复查询为 6 行多重集一致，6 个 Task 全部 `FINISHED`。native-compose artifact 覆盖 TPC-H `22/22 PASS`、只读拒绝和双 Worker 退出码 `0`，Java reference artifact 覆盖 `actual == expected`。

Run76 已校验的 Artifact 身份如下。Run72 的旧 Artifact ID 和 digest 只保留在[兼容性验证基线](compatibility.md)的历史上下文中，不能与 Run76 表格混用。

| Run76 Artifact | ID | ZIP SHA256 digest |
|---|---:|---|
| `trino-484-xduckdb-iceberg` | `16437519586` | `16a732ecf8c99c89b83859484f5f1916c793a5628a20b437d457ab647c1e485b` |
| `trino-484-xduckdb-native-compose` | `16436054540` | `2d46fbdd157db98f43d0b7c3e8a4cd6b6ba86de913b389dec2d1c5f6812dff3d` |
| `trino-484-iceberg-reference` | `16434463561` | `42e7cd8575bf83cc10c912f30875bd4637f649ab817d7154f28a18d426593a55` |

R64 `d4eba1237a5f6445d04de005a1b29f3f20005f53`、R63 `4ed324f10efc0195fdffabd9ea78fa3944794b35`、R56 `82cec68ecef6d3be9b6b829a154fc31ed6edb197`、R52 `67f3ce6a95b9a6291426a5e5d4469e21d389880c`、R45 `3f86cb41840714972431d337cfe68ea16746dfdc` 和 R22 `f3a35c2937541b834ff479e3b2f4a3f25067ac1e` 分别保留为历史能力、产品代码扩展或注释合同证据。历史结果仍绑定单宿主或 Compose、固定 fixture、SF1/SF10 窗口和当时开关组合，不能把旧 SHA 结果迁移到当前提交。

生产平替还需要独立 Review、跨物理主机、生产 Catalog/HDFS/真实数据、长稳与泄漏、故障组合、等资源 Java/Worker 性能、滚动升级和自动回滚证据。任何一项缺失时，整体替换结论仍为 `PARTIAL`。
