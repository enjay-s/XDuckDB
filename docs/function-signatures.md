# Trino functionId 精确签名合同

本文登记 DuckWorker 当前绑定的完整 Trino 484 `functionId`。合同 Gate 有 27 个源码锚点，
覆盖 26 个唯一 functionId；`count<t>(t):bigint` 同时有普通聚合和整分区窗口两个绑定入口。
函数名只用于阅读和日志，
真正决定兼容性的是 `functionId`、参数类型、返回类型、`functionKind` 和 catalog 身份。
新增或修改绑定必须同时更新 [`capability-matrix.md`](capability-matrix.md)、
[`plan-categories.md`](plan-categories.md) 和本页，并由文档合同 Gate 核对。

## 标量函数

| functionId | 绑定入口 | 状态 |
|---|---|---|
| `$not(boolean):boolean` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 支持 |
| `$like(varchar(x),likepattern):boolean` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 条件支持 |
| `year(date):bigint` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 条件支持 |
| `substring(varchar(x),bigint,bigint):varchar(x)` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 条件支持 |
| `least<e:orderable>(e):e` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 条件支持，仅 BIGINT |
| `greatest<e:orderable>(e):e` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 条件支持，仅 BIGINT |
| `$divide_round_to_scale(decimal(p,s),bigint):decimal(p,s)` | [`scalar.cpp`](../src/plan/function/scalar.cpp) | 条件支持 |

## 聚合函数

| functionId | 绑定入口 | 状态 |
|---|---|---|
| `count():bigint` | [`aggregate.cpp`](../src/plan/function/aggregate.cpp) | 支持 |
| `count<t>(t):bigint` | [`aggregate.cpp`](../src/plan/function/aggregate.cpp) | 条件支持 |
| `sum(bigint):bigint` | [`aggregate.cpp`](../src/plan/function/aggregate.cpp) | 支持 |
| `sum(decimal(p,s)):decimal(38,s)` | [`aggregate.hpp`](../src/plan/function/aggregate.hpp) | 条件支持 |
| `avg(decimal(p,s)):decimal(p,s)` | [`aggregate.hpp`](../src/plan/function/aggregate.hpp) | 条件支持 |
| `bool_or(boolean):boolean` | [`aggregate.cpp`](../src/plan/function/aggregate.cpp) | 条件支持 |
| `min<t:orderable>(t):t` | [`aggregate.cpp`](../src/plan/function/aggregate.cpp) | 条件支持 |
| `max<t:orderable>(t):t` | [`aggregate.cpp`](../src/plan/function/aggregate.cpp) | 条件支持 |

## 二元运算符

| functionId | 绑定入口 | 状态 |
|---|---|---|
| `$operator$equal<t:comparable>(t,t):boolean` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |
| `$operator$less_than<t:orderable>(t,t):boolean` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |
| `$operator$less_than_or_equal<t:orderable>(t,t):boolean` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |
| `$operator$subtract(bigint,bigint):bigint` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 支持 |
| `$operator$add<r_precision:min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38),r_scale:min(max(a_scale, b_scale), (min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38) - max((a_precision - a_scale), (b_precision - b_scale))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |
| `$operator$subtract<r_precision:min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38),r_scale:min(max(a_scale, b_scale), (min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38) - max((a_precision - a_scale), (b_precision - b_scale))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |
| `$operator$multiply<r_precision:min((a_precision + b_precision), 38),r_scale:min((a_scale + b_scale), if(((a_precision + b_precision) - (a_scale + b_scale)) > 32, 6, (38 - ((a_precision + b_precision) - (a_scale + b_scale)))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |
| `$operator$divide<r_precision:min((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))), 38),r_scale:min(max(6, ((a_scale + b_precision) + 1)), if(((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))) - max(6, ((a_scale + b_precision) + 1))) > 32, 6, (38 - ((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))) - max(6, ((a_scale + b_precision) + 1))))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)` | [`binary.cpp`](../src/plan/operator/binary.cpp) | 条件支持 |

## 窗口函数

窗口函数由 [`window.cpp`](../src/plan/node/window.cpp) 单独绑定。相同的
`count<t>(t):bigint` 会在聚合层和整分区窗口层分别校验，Gate 同时保留两个源码锚点。

| functionId | 绑定入口 | 状态 |
|---|---|---|
| `row_number():bigint` | [`window.cpp`](../src/plan/node/window.cpp) | 条件支持 |
| `rank():bigint` | [`window.cpp`](../src/plan/node/window.cpp) | 条件支持 |
| `dense_rank():bigint` | [`window.cpp`](../src/plan/node/window.cpp) | 条件支持 |
| `count<t>(t):bigint`，仅 `boolean` 整分区窗口 | [`window.cpp`](../src/plan/node/window.cpp) | 条件支持 |

## 合同边界

`min` 和 `max` 的源码使用 `std::string(function) + "<t:orderable>(t):t"` 动态拼接，
Gate 会同时检查源码中的函数名片段和本页完整 ID。`add`、`subtract`、`multiply` 和
`divide` 的 DECIMAL ID 包含 Trino 484 精度表达式，文档必须逐字保留，不能简化成
`decimal` 泛型签名。
窗口函数还必须匹配 `functionKind=WINDOW`、无参数、`BIGINT` 返回类型和允许的帧；
`count<t>(t):bigint` 的窗口形态额外要求唯一 `BOOLEAN` 参数、`ROWS` 整分区帧和完整分区输入。

未出现在本页的 functionId 即使在 DuckDB 中有同名函数，也不属于已验证兼容范围。
