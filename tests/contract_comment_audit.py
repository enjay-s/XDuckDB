#!/usr/bin/env python3
"""Audit contract comments on high-risk DuckWorker entry points.

The audit intentionally covers protocol ownership, blocking I/O, locks,
lifecycle and failure classification. It is not a requirement that every
getter or trivial accessor carry a long comment.
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
SRC_ROOT = REPO_ROOT / "src"


@dataclass(frozen=True)
class ContractRequirement:
    """描述一个高风险入口必须在附近注释中出现的最小合同关键词。"""
    path: str
    symbol: str
    keywords: tuple[str, ...]


REQUIREMENTS = (
    ContractRequirement(
        "protocol/task_update.hpp",
        "decode_iceberg_task_update",
        ("拥有", "invalid_argument", "不发起网络"),
    ),
    ContractRequirement(
        "protocol/task_update.hpp",
        "decode_output_buffers",
        ("invalid_argument", "outputIds"),
    ),
    ContractRequirement(
        "protocol/task_update.hpp",
        "decode_query_memory_limit",
        ("invalid_argument", "node_capacity"),
    ),
    ContractRequirement(
        "protocol/json_fields.hpp",
        "string_field",
        ("string_view", "JSON document", "复制"),
    ),
    ContractRequirement(
        "protocol/json_fields.hpp",
        "array_field",
        ("yyjson_val*", "JSON document", "invalid_argument"),
    ),
    ContractRequirement(
        "plan/fragment.hpp",
        "decode_bigint_scan_plan",
        ("复制", "不保留 JSON 指针", "invalid_argument"),
    ),
    ContractRequirement(
        "exchange/direct_exchange_client.hpp",
        "fetch_remote",
        ("一次有界 HTTP GET", "Task 锁", "异常"),
    ),
    ContractRequirement(
        "server/local_worker.hpp",
        "serve_local",
        ("阻塞", "node 为空", "释放"),
    ),
    ContractRequirement(
        "server/trino_node.hpp",
        "TrinoNode",
        ("构造期", "invalid_argument", "不发起网络"),
    ),
    ContractRequirement(
        "server/trino_node.hpp",
        "announce",
        ("2xx", "Coordinator"),
    ),
    ContractRequirement(
        "server/trino_node.hpp",
        "authenticate",
        ("HS256", "过期", "sub"),
    ),
    ContractRequirement(
        "server/trino_node.hpp",
        "allows_exchange",
        ("白名单", "回环"),
    ),
    ContractRequirement(
        "task/bigint_join.hpp",
        "bind",
        ("nullopt", "调用方", "拒绝"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "filter_rows",
        ("VARCHAR 视图", "源数据", "编码或复制"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "ScanTask",
        ("mutex", "串行", "HTTP 等待期间释放锁"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "update",
        ("拥有", "sequence", "重复 Fragment"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "step",
        ("推进一次计算", "等待", "重试"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "fetch_remote_page",
        ("持有状态锁", "网络等待期间释放"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "prefetch_remote_page",
        ("一个未消费响应", "token", "对应 Join source"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "results",
        ("token", "页", "协议错误"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "acknowledge",
        ("ACK", "token"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "cancel",
        ("abort", "中止"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "fail_resource",
        ("资源", "收敛到 failed"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "fail_plan_rejection",
        ("Fragment", "终态"),
    ),
    ContractRequirement(
        "task/scan_task.hpp",
        "fail_upstream_task",
        ("上游", "REMOTE_TASK_ERROR"),
    ),
    ContractRequirement(
        "exchange/result_buffer.hpp",
        "ResultBuffer",
        ("mutex", "token", "硬预算"),
    ),
    ContractRequirement(
        "exchange/result_buffer.hpp",
        "try_push",
        ("false", "背压", "保留原页"),
    ),
    ContractRequirement(
        "exchange/result_buffer.hpp",
        "read",
        ("确认", "token", "拥有页副本"),
    ),
    ContractRequirement(
        "exchange/result_buffer.hpp",
        "destroy",
        ("立即释放", "没有并发"),
    ),
    ContractRequirement(
        "exchange/broadcast_buffer.hpp",
        "BroadcastBuffer",
        ("Task 锁", "只保存一份", "消费者"),
    ),
    ContractRequirement(
        "exchange/broadcast_buffer.hpp",
        "push",
        ("取得 page 的所有权", "false"),
    ),
    ContractRequirement(
        "exchange/broadcast_buffer.hpp",
        "drained",
        ("最终消费者配置", "关闭"),
    ),
    ContractRequirement(
        "engine/query_pipeline.hpp",
        "QueryPipeline",
        ("连接由调用方持有", "串行"),
    ),
    ContractRequirement(
        "engine/query_pipeline.hpp",
        "step",
        ("waiting", "异常返回"),
    ),
    ContractRequirement(
        "engine/query_pipeline.hpp",
        "output",
        ("字符串视图", "下次 step", "chunk"),
    ),
    ContractRequirement(
        "engine/remote_page_stream.hpp",
        "RemotePageStream",
        ("State", "响应体", "锁"),
    ),
    ContractRequirement(
        "engine/remote_page_stream.hpp",
        "push",
        ("body", "唤醒", "State 锁"),
    ),
    ContractRequirement(
        "engine/remote_page_stream.hpp",
        "finish",
        ("EOS", "唤醒"),
    ),
    ContractRequirement(
        "iceberg/parquet_scan.hpp",
        "ParquetScan",
        ("connection 必须", "串行使用"),
    ),
    ContractRequirement(
        "iceberg/parquet_scan.hpp",
        "next_columns",
        ("VARCHAR 视图", "下一次读取", "ParquetScan"),
    ),
    ContractRequirement(
        "task/executor.hpp",
        "Executor",
        ("线程", "不拥有 Task", "生命周期 owner"),
    ),
    ContractRequirement(
        "task/executor.hpp",
        "submit",
        ("锁之外执行", "stop 后提交", "丢弃"),
    ),
    ContractRequirement(
        "task/executor.hpp",
        "stop",
        ("丢弃尚未开始", "join"),
    ),
    ContractRequirement(
        "task/split_queue.hpp",
        "apply",
        ("整批校验", "原子", "不执行 split"),
    ),
    ContractRequirement(
        "task/split_queue.hpp",
        "try_pop",
        ("nullopt", "封口"),
    ),
    ContractRequirement(
        "task/split_queue.hpp",
        "input_complete",
        ("不代表", "完成"),
    ),
    ContractRequirement(
        "plan/fragment.hpp",
        "bind_partition_values",
        ("复制", "field ID", "invalid"),
    ),
    ContractRequirement(
        "plan/node/join.cpp",
        "decode_join",
        ("逻辑分布", "物理输入布局", "residual"),
    ),
    ContractRequirement(
        "plan/node/aggregation.cpp",
        "decode_grouped_aggregation",
        ("nullopt", "invalid_argument", "调用期间借用"),
    ),
    ContractRequirement(
        "task/resource_limit.hpp",
        "ResourceLimitExceeded",
        ("资源 owner", "脱敏", "错误码"),
    ),
    ContractRequirement(
        "exchange/upstream_task_failure.hpp",
        "UpstreamTaskFailure",
        ("task ID", "实例", "REMOTE_TASK_ERROR"),
    ),
)


def strip_comments(source: str) -> str:
    """Remove comments while preserving source text enough for line lookup."""
    result: list[str] = []
    index = 0
    in_string: str | None = None
    while index < len(source):
        char = source[index]
        if in_string:
            result.append(char)
            if char == "\\" and index + 1 < len(source):
                result.append(source[index + 1])
                index += 2
                continue
            if char == in_string:
                in_string = None
            index += 1
            continue
        if char in {'"', "'"}:
            in_string = char
            result.append(char)
            index += 1
            continue
        if char == "/" and index + 1 < len(source) and source[index + 1] == "/":
            newline = source.find("\n", index + 2)
            index = len(source) if newline == -1 else newline
            continue
        if char == "/" and index + 1 < len(source) and source[index + 1] == "*":
            end = source.find("*/", index + 2)
            if end == -1:
                break
            index = end + 2
            continue
        result.append(char)
        index += 1
    return "".join(result)


def find_declaration_line(source: str, symbol: str) -> int | None:
    """在剥离注释后的源码中定位函数声明或类型定义行，避免把注释行误判为入口。"""
    declaration_patterns = (
        re.compile(r"^\s*(?:template\s*<[^>]*>\s*)?[A-Za-z_][\w:<>,\*\&\s]*?\b" + re.escape(symbol) + r"\s*\("),
        re.compile(r"^\s*(?:explicit\s+)?[A-Za-z_]\w*\s+" + re.escape(symbol) + r"\s*\("),
        re.compile(r"^\s*(?:explicit\s+)?" + re.escape(symbol) + r"\s*\("),
    )
    for line_number, line in enumerate(source.splitlines(), start=1):
        stripped = line.strip()
        if stripped.startswith(("//", "/*", "*")):
            continue
        if any(pattern.search(line) for pattern in declaration_patterns):
            return line_number
    if symbol in {"ScanTask", "ResultBuffer", "BroadcastBuffer", "QueryPipeline", "RemotePageStream",
                  "ParquetScan", "Executor", "ResourceLimitExceeded", "UpstreamTaskFailure"}:
        for line_number, line in enumerate(source.splitlines(), start=1):
            if re.search(r"^\s*(?:class|struct)\s+" + re.escape(symbol) + r"\b", line):
                return line_number
    return None


def comment_window(lines: list[str], declaration_line: int, symbol: str) -> str:
    """收集声明前后的注释窗口，并在需要时纳入类型或实现体中的合同说明。"""
    declaration_index = declaration_line - 1
    end = declaration_index
    start = end

    # Header contracts often place a detailed paragraph several lines above a
    # declaration while blank lines separate the paragraph from the signature.
    # Scan a bounded preceding region and retain only comment lines, which
    # keeps the check focused on documentation rather than nearby code.
    preceding = lines[max(0, declaration_index - 45):declaration_index]
    window = [line for line in preceding if line.strip().startswith(("//", "/*", "*"))]

    if symbol in {"ScanTask", "ResultBuffer", "BroadcastBuffer", "QueryPipeline", "RemotePageStream", "ParquetScan", "Executor"}:
        class_pattern = re.compile(r"^\s*(?:class|struct)\s+" + re.escape(symbol) + r"\b")
        class_start = None
        for index, line in enumerate(lines):
            if class_pattern.search(line):
                class_start = index
                break
        if class_start is not None:
            class_region = lines[class_start:min(len(lines), class_start + 180)]
            window.extend(line for line in class_region if line.strip().startswith(("//", "/*", "*")))
    else:
        # Include the body of the immediately following definition when the
        # header declaration is only a prototype and the detailed ownership
        # contract is repeated at the implementation entry point.
        body_region = lines[declaration_index:min(len(lines), declaration_index + 80)]
        window.extend(line for line in body_region if line.strip().startswith(("//", "/*", "*")))

    return "\n".join(window)


def audit_requirement(requirement: ContractRequirement, src_root: Path = SRC_ROOT) -> list[str]:
    """核对单个高风险入口的合同关键词，返回可定位的缺失说明。"""
    path = src_root / requirement.path
    if not path.exists():
        return [f"missing {requirement.path}"]
    source = path.read_text(encoding="utf-8")
    line = find_declaration_line(strip_comments(source), requirement.symbol)
    if line is None:
        return [f"{requirement.path}: cannot locate {requirement.symbol}"]
    lines = source.splitlines()
    window = comment_window(lines, line, requirement.symbol)
    missing = [keyword for keyword in requirement.keywords if keyword not in window]
    if missing:
        return [
            f"{requirement.path}:{line} {requirement.symbol} missing contract keywords: "
            + ", ".join(missing)
        ]
    return []


def main(argv: list[str] | None = None) -> int:
    """解析仓库或文件参数，核对高风险入口合同注释覆盖，并输出可定位的缺失项。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-root", type=Path, default=SRC_ROOT, help="source root for ad-hoc checks")
    args = parser.parse_args(argv)

    failures: list[str] = []
    for requirement in REQUIREMENTS:
        failures.extend(audit_requirement(requirement, args.src_root))

    if failures:
        print("contract comment audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    print(f"contract comment audit PASS: {len(REQUIREMENTS)} high-risk contracts")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
