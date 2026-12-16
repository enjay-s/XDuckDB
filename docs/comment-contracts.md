# 企业级函数注释与合同审计

本文定义 DuckWorker 公开头文件和复杂实现的注释标准。注释是接口合同的一部分，用于让新维护者直接确认所有权、生命周期、异常、锁和兼容边界；注释不替代编译器、测试或 GitHub Actions 证据。

## 注释分级

| 层级 | 必须说明的内容 | 示例位置 |
|---|---|---|
| 模块或类型 | 职责、拥有的资源、不可变/线程安全边界 | `src/task/scan_task.hpp`、`src/exchange/result_buffer.hpp` |
| 公开函数 | 输入所有权、返回值生命周期、异常、阻塞和锁 | `src/protocol/task_update.hpp`、`src/exchange/direct_exchange_client.hpp` |
| 复杂算法 | 数值口径、状态迁移、重试、背压和回滚条件 | `src/engine/decimal.hpp`、`src/task/grouped_aggregation.hpp` |
| 简单 getter/映射 | 可只写语义或不写，避免复述函数名 | 纯访问器和类型映射函数 |

## 必须显式回答的问题

1. `string_view`、yyjson、DuckDB chunk、HTTP body 或 Page 视图归谁所有，何时失效。
2. 非法 JSON、不支持的 Fragment、类型溢出、OOM、spill、上游失败和取消分别抛出什么或进入什么状态。
3. 函数是否加锁，是否在锁内执行 HTTP、DuckDB、磁盘或其他可能阻塞的操作。
4. C API 句柄、临时表、Appender、Page、响应体和线程由谁释放。
5. 默认值、上限、错误码、重试状态和 Trino 版本是否与当前实现一致。
6. 注释描述的是当前代码事实，还是尚未实现的目标。未实现能力必须写入能力矩阵或准出清单，不能写成已支持。

## 禁止的注释

- 逐行复述代码，例如“调用函数并返回结果”。
- 只写英文函数名的中文翻译，不提供所有权、错误或并发信息。
- 在注释中写入凭据、完整 QueryInfo、内部主机、完整日志或敏感响应。
- 用注释掩盖未实现分支、未验证性能或未闭合的生产 Gate。
- 为生成文档工具堆砌无行为含义的空标签。

## 审计方式

注释修改必须保持非注释 token 等价。审计时使用
[`tests/comment_token_audit.py`](../tests/comment_token_audit.py) 剥离 C/C++ 注释和空白，
保留字符串、字符常量和原始字符串字面量，再比较修改前后的 token 流：

```sh
python3 tests/comment_token_audit.py /path/to/before/src /path/to/after/src
```

合同覆盖检查使用
[`tests/contract_comment_audit.py`](../tests/contract_comment_audit.py)：

```sh
python3 -m unittest tests.contract_comment_audit_test
python3 tests/contract_comment_audit.py
python3 -m unittest tests.header_contract_audit_test
python3 tests/header_contract_audit.py
python3 -m unittest tests.configuration_contract_audit_test
python3 tests/configuration_contract_audit.py
python3 -m unittest tests.workflow_command_audit_test
python3 tests/workflow_command_audit.py
python3 -m unittest tests.docs_contract_audit_test
python3 tests/docs_contract_audit.py
python3 -m unittest tests.doc_freshness_audit_test
python3 tests/doc_freshness_audit.py
python3 -m unittest tests.python_docstring_audit_test
python3 tests/python_docstring_audit.py
```

Python 测试与部署脚本使用独立的 docstring 合同 Gate。[`tests/python_docstring_audit.py`](../tests/python_docstring_audit.py)
递归扫描 `tests/` 和 `deploy/` 下的 Python 文件，要求模块、类、顶层函数、方法和嵌套 helper
提供非复述性说明。`test_*` 方法可以省略 docstring，因为测试方法名和断言本身应表达场景；
如果编写 `test_*` docstring，也必须说明具体前置状态、注入故障或验收边界，不能使用模板句。

合格的 Python docstring 必须说明至少一项可验证语义，例如输入格式、返回结构、进程或 HTTP 副作用、
超时与重试、鉴权、资源回收、证据文件、失败分类或测试合同。审计器拒绝长度不足、与对象名相同以及
“辅助逻辑”“场景的行为合同”“明确输入、输出和资源副作用”等模板占位文本。该 Gate 只证明文档字符串
不是空壳，不替代 Python 单测、真实 Worker HTTP 回放、Compose 验证或精确 SHA CI。

关键词检查当前维护 51 个高风险入口的最小合同词，覆盖协议解码、JSON 视图所有权、Fragment 绑定、HTTP 入站、注册和
JWT 校验、Exchange peer 白名单、Direct Exchange、Task 状态机、Split 原子准入与完成口径、
分区绑定、资源/上游错误分类、输出缓冲、DuckDB pipeline、Remote Page、Parquet 扫描和调度器。
它不要求简单 getter 或纯访问器堆叠长注释，也不能替代代码审查和精确 SHA CI。

[`tests/header_contract_audit.py`](../tests/header_contract_audit.py) 用保守的括号和花括号作用域解析扫描
`src/**/*.hpp` 中的函数原型，只检查命名空间、类或结构体浅作用域内以分号结束的声明。它把
`string_view`、DuckDB C API、Page/Chunk/Buffer、HTTP、Task、Pipeline、连接、句柄和高风险动词
识别为风险入口。当前仓基线为 277 个原型、215 个高风险原型且全部有直接合同或类型级 RAII 合同。
析构函数、构造函数和删除的复制成员可由紧邻的类型级所有权合同覆盖；内联函数体中的局部变量、
`if/for/while` 和控制语句不会被误判为原型。新增风险原型时必须在同一变更中补直接合同，或让类型
注释明确覆盖特殊成员的所有权和删除语义。

[`tests/configuration_contract_audit.py`](../tests/configuration_contract_audit.py) 从
`src/server/main.cpp` 提取 Worker 进程直接读取的 `XDUCKDB_*` 变量，并核对
[配置参考](configuration.md) 的节点、内存、Exchange、停机、执行开关和 S3 章节。它另外固定
Compose 编排变量与测试/诊断专属变量的文档归属；共享变量只在最接近的 owner 章节计数，
当前基线为进程 27 个、Compose 专属编排/夹具 8 个、测试和诊断 Runner 专属 4 个。
该 Gate 防止新增启动参数或夹具变量只改代码、不改 canonical 配置说明，
但不验证变量取值边界、真实部署或 secret 管理。

文档合同检查使用
[`tests/docs_contract_audit.py`](../tests/docs_contract_audit.py)，校验仓内全部根 Markdown 和
`docs/**/*.md` 的相对链接、页内与跨文件锚点、根 Markdown H1、`docs/README.md` 页面索引、
Markdown 反引号中的仓库源码路径、`docs/api.md` 与
`local_worker.cpp` 的 Trino 路由表、`TaskHttpRejections` 的 503 reason 枚举与
`docs/api.md` 原因表、`Retry-After` 和 `task_http_503` 指标合同、两个出站 HTTP client
入口的文档锚点、源码识别的全部 Trino JSON `@type` 标签与 `docs/plan-categories.md`
协议标签字典，以及
`docs/assets/*.svg` 的 `viewBox`、`title`、`desc`、主题色数量和自包含边界。该检查只证明
文档、路由和图形合同没有明显漂移，不替代真实 HTTP 回放、Trino 端到端验证或视觉三视口语义验收。
同一审计还维护 12 个计划绑定符号合同，覆盖 TaskUpdate 解码、Fragment 总绑定、表达式、
标量/聚合函数、二元运算符、类型映射、Join 和 Window。每个合同同时固定源码定义片段，以及
`plan-parsing.md` 或 `plan-categories.md` 中的引用；函数改名、文档入口删除或源码锚点漂移会
直接失败。该 Gate 只做显式符号和文本锚点核对，不解析完整 C++ AST，也不把 SQL 函数名当作
C++ 符号。
[`tests/doc_freshness_audit.py`](../tests/doc_freshness_audit.py) 阻止非 canonical 文档把旧 SHA 或
旧 Run 写成“当前远端 HEAD”；历史证据必须显式标注历史基线，并指向发布准出和供应链两个实时身份 owner。

CI 的 `核对注释 token 审计工具` 步骤还运行
[`tests/workflow_command_audit.py`](../tests/workflow_command_audit.py) 及其单测。该 guard
直接解析 `.github/workflows/build.yml` 中由 `python3` 启动的 `tests/*.py` 命令，确认脚本路径
真实存在，并拒绝 `tests.contract_comment_audit.py` 这类把目录分隔符写成点号的命令。
CI 同时运行 Python docstring 审计器及其单测，防止测试和部署 helper 退化为不可恢复的命名代码。
结构性头文件合同审计继续覆盖关键词目录之外的新增高风险原型，配置合同 Gate 覆盖环境变量文档漂移，
Python docstring Gate 则覆盖
测试和部署 helper 的生命周期、副作用与失败语义。
CI 还运行文档新鲜度审计及其单测，防止能力矩阵和第三方声明把历史 CI 身份误写成当前身份。

单文件或目录都可以作为参数。工具退出码 `0` 表示 token 流一致，`1` 表示存在可执行 token
差异，`2` 表示输入文件集合或词法状态不合法。工具保留普通字符串、字符常量、C++ 编码前缀和原始
字符串字面量；`tests/comment_token_audit_test.py` 固定这些词法边界。CI 的 supply-chain Job 会运行
注释 token 测试、合同注释测试、workflow 路径 guard、文档链接与路由合同、合同关键词审计和
`src` 自比较。`git diff --check`、聚焦 Python 合同、增量构建和 CTest 仍按风险执行。纯注释提交
仍会触发精确 SHA CI，不能把旧 SHA 的成功迁移到新 SHA。

## 当前范围

核心合同已经覆盖 HTTP 入站与注册、TaskUpdate JSON 解码、yyjson 视图生命周期、Trino Page/Block 编解码、Fragment 绑定、Split 队列、Task 状态机、DuckDB pipeline、RemoteSource、Parquet 扫描、结果缓冲、Direct Exchange、DECIMAL 数值口径和资源错误映射。

协议 JSON 访问器必须明确返回的 `yyjson_val*` 和 `string_view` 只在 JSON document 存活期间有效。`ResultBuffer`、`BroadcastBuffer`、`Executor`、`QueryPipeline` 和 `RemotePageStream` 等共享对象必须说明锁、串行调用、C API 句柄和字符串视图的失效边界。

计划绑定层的 `yyjson_val*` 和 `string_view` 同样只在单次 `decode_bigint_scan_plan()` 调用内有效。`BigintScanPlan`、`ScalarExpression`、`AggregateCall` 的长期字段必须复制常量、类型枚举、精度、刻度和字符串，不能保存 JSON 指针。类型映射函数把 Trino 逻辑类型、Iceberg 扫描类型和 Trino Block 物理编码分开校验，未知类型或不匹配 Block 直接抛 `std::invalid_argument`。

`ScanTask` 自身不暴露内部 `mutex`。HTTP 层和调度层在 `TaskEntry::mutex` 下调用其公开方法。计算线程调用 `step()` 时可以持有该锁执行本地 DuckDB、Parquet 或磁盘工作，因此状态接口可能等待锁或读取已发布快照；远端取页是例外，`fetch_remote_page()` 在阻塞 HTTP 期间释放锁，网络返回后重新取得锁再提交响应。`timing()` 返回的引用只能在同一锁保护下使用。

企业级覆盖不以“每个函数都有注释”为目标，而以协议、并发、资源和生命周期关键路径无合同盲区为目标。新增模块或改变所有权边界时，应在同一变更中补齐对应合同。

## 关键入口合同索引

| 入口 | 必须让调用方直接确认的合同 |
|---|---|
| `protocol::decode_iceberg_task_update()` | 输入 `string_view` 只在调用内使用；返回的 `TaskUpdate` 拥有 Fragment 和 split 字符串；不发起网络或文件访问；畸形请求抛 `invalid_argument`。 |
| `protocol::decode_output_buffers()` | 只解析 `outputIds` 合同；非广播消费者必须连续、封口且从 0 开始；广播消费者可独立编号但初始 token 为 0。 |
| `protocol::decode_query_memory_limit()` | 无 Session 覆盖时返回节点默认额度；非法内存量不回退为无限额度；`resource_overcommit=true` 才允许使用节点容量。 |
| `engine::apply_connection_operator_memory_limit()` | `bytes=0` 表示不设置 Connection-local 限额；正整数只通过无符号整数 SQL 写入固定 DuckDB 设置；设置失败由调用方断开已建立的 C API 句柄。 |
| `task::QueryMemoryLimit` | 保存单个 Connection 的算子额度；同一 Task 的多个 Connection 不共享、不累计该额度，零值表示沿用 DuckDB 实例全局配置。 |
| `plan::decode_bigint_scan_plan()` | 输入 Fragment 是已复制字符串；返回计划复制符号、常量、精度和字符串；JSON 合同错误与 `UnsupportedFragment` 分开。 |
| `plan::detail::decode_expression()` | `yyjson_val*` 和类型视图只在绑定调用内有效；`ScalarExpression` 只保存通道、枚举和常量副本。 |
| `plan::detail::aggregate_call()` | `AggregateCall` 是绑定中间态，`input_type`、`result_type` 和 `argument` 不得逃逸到长期计划。 |
| `exchange::ResultBuffer` | 内部 mutex 保护 token、页队列和字节预算；GET 隐式 ACK；`destroy()` 不等消费者，调用方必须先排除并发读取。 |
| `exchange::BroadcastBuffer` | 共享页只存一份；回收水位取所有未关闭消费者的最小 token；`abort()` 立即终止所有消费者。 |
| `exchange::ResultBuffer::buffered_bytes()` / `first_token()` / `acknowledgements()` | 都是锁内快照；字节数只覆盖序列化 Page，ACK 时间只描述前缀回收，不代表消费者处理耗时。 |
| `exchange::BroadcastBuffer::has_consumer()` / `consumer()` / `push()` / `drained()` | Task 锁内使用；未封口可懒登记消费者，push 失败时页面所有权不转移，drained 必须同时满足最终封口和全部已知消费者关闭。 |
| `exchange::fetch_remote()` | 同步一次有界 HTTP GET；返回 `RemotePage.body` 归调用方；失败响应先核验 TaskStatus，协议身份不匹配直接抛异常。 |
| `task::ScanTask` | 对象自身无锁，`TaskEntry::mutex` 是唯一串行点；`timing()` 引用不能跨锁保存；远端 HTTP 等待期间释放状态锁。 |
| `task::SplitQueue::apply()` | 整批先校验再原子提交；sequence 相同但内容不同、同批重复、未知来源或封口后新增均抛错；函数只改队列元数据，不执行 split。 |
| `task::SplitQueue::snapshot()` | 只返回队列 deque 中尚未弹出的数量；调用方持有 Task 状态锁时得到一致快照，已弹出工作由 `ScanTask` 另外统计。 |
| `task::ScanTask::split_scheduler_snapshot()` | 在 Task 状态锁内合并队列、本地待执行/执行中和远端响应工作项；driver 数和标准 weight `100` 的口径必须与 TaskStatus 消费方一致，不能把 Coordinator 未确认 split 算入 Worker 本地快照。 |
| `server::duration_text()` | 将非负纳秒格式化为 Airlift `Duration` 可解析的 `ns/us/ms/s`；零值输出 `0s`，不能把未知指标格式化成虚假采样。 |
| `task::ResourceLimitExceeded` | `Kind` 必须区分 Worker Exchange、DuckDB 内存/spill、上游 Exchange/spill；消息只含脱敏原因，HTTP 层据此映射 Trino 错误码。 |
| `exchange::UpstreamTaskFailure` | 只有核验 task ID、实例和 `FAILED/FAILING` 终态后才能构造；保留原始错误名，网络重试和协议不匹配不能伪装成上游权威失败。 |
| `engine::QueryPipeline` | 连接由外部持有且晚于 pipeline；`output()` 的字符串视图只在当前 chunk/下一次推进前有效。 |
| `engine::RemotePageStream` | `State` 持有响应 body 和页视图；DuckDB 执行与取页替换通过状态锁协调；析构前不得仍有 DuckDB 读取。 |
| `engine::RemotePageStream::waiting()` / `retained_page_bytes()` / `work()` | 分别返回等待点、body 字节和累计处理计时的锁内快照；`work()` 不含 HTTP 传输等待。 |
| `iceberg::ParquetScan` | 连接由调用方持有并串行使用；`next_columns()` 返回的变长视图在下一次读取或析构前有效。 |
| `task::Executor` | 调度锁只保护到期作业队列；回调在锁外执行，`stop()` join 已出队回调，不延长 Task 或连接所有权。 |
| `task::Executor::stop()` / `submit()` | `stop()` 幂等、清空未开始作业并 join 工作线程；停止后的 submit 静默丢弃，调用方不能依赖停机后延迟回调执行。 |
| `engine::matches()` | 私有 ScanDomain 行过滤必须保留 NULL 的 `null_allowed` 语义和每个区间端点的开闭边界。 |
| `exchange::fetch_remote()` | 一次调用只做一次有界 GET；重试、退避和 token 推进留在 `ScanTask`，返回 body 归 `RemotePage`。 |
| `engine::evaluate_numeric()` | 返回未缩放整数；NULL 转 `nullopt`，DECIMAL 的 precision/scale 仍由表达式合同持有，调用方不能把整数直接当十进制结果。 |
| `engine::matches_scan()` | 先 AND 所有 ScanDomain，再求 residual；FALSE 与 UNKNOWN 都不保留，运行期不重新解释 Trino 表达式。 |
| `plan::detail::aggregate_outputs()` | 按 groupingSets 和 aggregations 的 JSON 顺序生成输出；返回的 `string_view` 只在绑定文档存活期有效。 |
| `plan::detail::decode_decimal_sum()` | `nullopt` 表示不是该专用形态；识别成功但布局非法时必须抛错，不能退回普通聚合产生错误状态。 |
| `plan::detail::bind_bigint_aggregation()` | 只接受已证明的 BIGINT 全局 SUM、单键分组 SUM 和单键 DISTINCT；通过输出 operation 固定 PARTIAL/FINAL 路径。 |
| `plan::detail::bind_null_aware_anti_join()` | 同时验证 REPLICATED、NOT(semi marker)、键类型和广播 RemoteSource，不能只按 Join 节点名绑定。 |
| `plan::detail::decode_join()` 的 `partitioned_replicated` | 区分逻辑 `distributionType=REPLICATED` 与物理分区探测/右侧 REPLICATE；residual 布局必须包含未出现在 `rightOutputSymbols` 中的物理列。 |
| `plan::detail::decode_grouped_aggregation()` 的 `preGroupedSymbols` | 只接受全部分组键的排列，不按数组顺序改变执行键通道；SINGLE 原始 Join 聚合不能被误当成已合并状态。 |
| `task::ScanTask` 的 raw SINGLE 聚合分支 | 没有 `intermediate_aggregation_` 时仍允许 `finalize_local_aggregation_` 消费 Join 输出，并把结果交给外层 PARTIAL `grouped_aggregation_`。 |
| `plan::detail::decode_top_n()` | 嵌套 TopN 必须具有相同 count、排序键和一致 Local Exchange；通道映射到最终输出后才允许执行。 |
| `plan::detail::decode_limit()` | 拒绝 TIES 和预排序输入；最终 Limit 必须 SINGLE，PARTIAL Limit 只能随 TableScan 下推。 |
| `server::state_name()` / `response_limit()` / `thread_cpu_time()` | 分别固定 Trino 状态映射、Max-Size 单位与硬上限、线程 CPU 采样失败语义；未知状态必须 fail fast。 |
| `server::TaskScheduler` | 计算、Exchange、Prefetch 是独立有界线程池；`stop()` join 回调，调度作业内部重新取得 Task 锁。 |
| `server::task_status()` / `task_info()` / `task_timing()` / `exchange_timing()` | 状态 JSON 按首个权威错误分类，调度计数来自真实 SplitQueue/ScanTask 快照，blocked time 只输出已测量 owner；计时允许并行且有界，只输出脱敏诊断，不输出凭据或完整 QueryInfo。 |
| `server::main()` | 负责信号屏蔽、配置加载、DuckDB/TrinoNode 装配和 HTTP 生命周期；运行期 Task 错误不直接终止进程。 |
| `plan::BigintScanPlan` | 长期计划只保存复制值和类型枚举，不保存 `yyjson_val*`、`string_view` 或 HTTP body 指针。 |

### Python 诊断与脱敏入口

Native Compose Runner 的脱敏函数属于安全边界，注释必须固定输入密钥来源、替换顺序和失败诊断所有权，不能只描述字符串替换。

| 入口 | 必须让调用方直接确认的合同 |
|---|---|
| `redact_diagnostic_text()` | 同时处理 JWT、环境变量中的敏感命名值和 `extra_values` 运行时密钥；先按长度降序去重替换，避免短密钥前缀破坏长密钥。 |
| `redaction_handshake_line()` / `parse_redaction_handshake()` | 握手只用于 Runner 与同一 CI 管道中的外层过滤器，base64 不构成加密；解析失败返回空列表或 `None` 的语义必须区分普通日志与无效握手。 |
| `redact_stream()` | 消费握手后才学习动态密钥；握手行不得原样透传；未启用握手时只使用过滤器进程环境。 |
| `artifact_redaction.redact_bytes()` | 在 Artifact 上传前替换 Runner、Windows 和个人目录绝对路径；长环境路径先替换，文本与二进制按后缀分离，不改变查询结果。 |
| `artifact_redaction.redact_directory()` / CLI | 递归重写受约束的文本证据并输出 `artifact-redaction.json`；超过文件或总量预算、读取失败时报告 `FAIL`，不能静默上传未脱敏目录。 |
| `write_diagnostic_command()` / `collect_compose_diagnostics()` / `collect_failure_diagnostics()` | 诊断命令超时或失败只写入证据，不覆盖原始业务异常；`extra_values` 必须贯穿 stdout、stderr、异常文本、traceback 和 Compose 日志。 |
| `run_demo.main()` | 仅在 `XDUCKDB_REDACTION_HANDSHAKE=1` 时于 Compose 输出前发送一次握手；三个运行时密钥必须同时传给失败诊断；直接运行不输出握手。 |

这些入口由 `tests/native_compose_diagnostics_test.py` 和 `tests/workflow_command_audit_test.py` 固定行为与 CI 接线。合同注释不能替代真实 CI Artifact 的密钥扫描和内容复算。

新增公开函数时，如果它返回借用视图、接受 `yyjson_val*`、管理 C API 句柄、执行阻塞 I/O 或改变共享缓冲水位，头文件注释必须至少覆盖所有权、异常和锁三项。简单 getter 可以只写语义，避免复述函数名。

复杂 `.cpp` 实现还应在状态转移点写清“谁移动所有权、何时推进 token、失败后由谁释放”。`src/task/scan_task.cpp` 的审计落点如下。

| 实现入口 | 注释必须固定的合同 |
|---|---|
| `ScanTask::update()` | 先校验输出缓冲和 RemoteSplit 身份，再由 `SplitQueue::apply()` 原子提交；后续更新不重新绑定 Fragment。 |
| `ScanTask::fetch_input()` / `fetch_remote_page()` | 游标先移出队列，HTTP 期间释放 `TaskEntry::mutex`；异常跨锁带回，响应只在状态仍匹配时接收。 |
| `ScanTask::consume_remote()` | 空页、可重试失败和 EOS 的 token 推进条件不同；只有页写入 stream、算子或输出编码后才推进消费位置。 |
| `ScanTask::filter_rows()` / `project_rows()` | 返回的 VARCHAR 可能借用输入 chunk 或 Page body；调用方必须在当前 step 周期内编码或复制。 |
| `ScanTask::publish_rows()` / `publish_projection()` | `Output.pending` 拥有编码后的长期字节，但尚未计入 `ResultBuffer` 预算；分片和单页上限按当前输出合同计算。 |
| `ScanTask::flush_pages()` | 容量不足时保留队首页并返回 `blocked_on_output`，成功入队后才转移字节所有权和统计计数。 |
| `ScanTask::step_join_pipeline()` | 广播临时表必须先封口，多路 source 的 waiting/running/output 状态分别映射到 Task 状态机。 |
| `ScanTask::release()` | 调用方持有 Task 锁；先中止缓冲和 pipeline，再复位连接、响应、游标和诊断引用，最后清空 `results_`。 |

## 验收边界

本文件只约束注释和可恢复的代码合同。它不证明任意 Trino 版本、Connector、HDFS、生产 Catalog、跨物理主机、长稳、等资源性能或安全审计已经通过。这些 Gate 以 [企业发布准出清单](release-readiness.md) 和精确提交的 CI/Artifact 证据为准。
