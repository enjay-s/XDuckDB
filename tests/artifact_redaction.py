#!/usr/bin/env python3
"""在 CI Artifact 上传前规范化公开 Runner 路径和敏感诊断文本。

该模块只处理准备公开的证据副本，不修改测试输出目录中的原始日志。路径替换先于
通用敏感值替换执行，避免绝对工作区路径被密钥规则或日志轮转内容遗漏。
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import sys


REPO_ROOT = Path(__file__).resolve().parents[1]
MAX_FILE_BYTES = 16 * 1024 * 1024
MAX_TOTAL_BYTES = 128 * 1024 * 1024
TEXT_SUFFIXES = {
    ".log",
    ".txt",
    ".json",
    ".jsonl",
    ".yaml",
    ".yml",
    ".properties",
    ".conf",
    ".cfg",
    ".ini",
}

# GitHub-hosted Runner 和本机用户目录都属于不应进入公开 Artifact 的绝对路径。
# 这里只保留路径形态正则，不在源码中写入真实用户目录。
HOME_PATH_PATTERN = re.compile(
    rb"/(?:(?:data[0-9]+/)?home|Users)/[A-Za-z0-9_.-]+/[^\s\"'`<>]*"
)
WINDOWS_HOME_PATH_PATTERN = re.compile(
    rb"(?i)[A-Z]:[\\/]+Users[\\/]+[A-Za-z0-9_.-]+(?:[\\/]+[^\s\"'`<>]*)?"
)
GITHUB_WORKSPACE_PATTERN = re.compile(rb"(?m)^(?P<prefix>\s*(?:GITHUB_WORKSPACE|workspace)\s*=\s*).+$")


def runner_path_replacements(env: dict[str, str] | None = None) -> list[tuple[bytes, bytes]]:
    """返回需要整体替换的环境路径；长路径优先，避免父路径先破坏子路径。"""
    environment = os.environ if env is None else env
    candidates = []
    for key in ("GITHUB_WORKSPACE", "RUNNER_WORKSPACE", "RUNNER_TEMP", "RUNNER_TOOL_CACHE", "HOME"):
        value = environment.get(key, "")
        if value:
            candidates.append((value.encode("utf-8", errors="surrogateescape"), b"<CI_" + key.encode("ascii") + b">"))
    return sorted(candidates, key=lambda item: len(item[0]), reverse=True)


def redact_bytes(content: bytes, env: dict[str, str] | None = None) -> bytes:
    """替换文本字节中的 Runner、个人目录和显式工作区赋值，保留其余诊断信息。"""
    redacted = content
    for source, replacement in runner_path_replacements(env):
        if source:
            redacted = redacted.replace(source, replacement)
    redacted = HOME_PATH_PATTERN.sub(b"<WORKSPACE>", redacted)
    redacted = WINDOWS_HOME_PATH_PATTERN.sub(b"<WORKSPACE>", redacted)
    redacted = GITHUB_WORKSPACE_PATTERN.sub(lambda match: match.group("prefix") + b"<WORKSPACE>", redacted)
    return redacted


def is_text_candidate(path: Path) -> bool:
    """按后缀、日志轮转命名和常见日志文件名判断是否需要执行文本脱敏。"""
    if path.suffix.lower() in TEXT_SUFFIXES:
        return True
    name = path.name.lower()
    if name in {"server.log", "launcher.log", "object-store.log", "compose.log", "run.log"}:
        return True
    # Logback 轮转文件可能命名为 server.log-20261216.063521，不能只按最终后缀判断。
    return ".log-" in name or ".log." in name


def redact_report_path(path: str | Path, env: dict[str, str] | None = None) -> str:
    """把报告中的路径字段转换为不含本机身份的稳定文本。"""
    raw = os.fsencode(path)
    return redact_bytes(raw, env).decode("utf-8", "surrogateescape")


def redact_file(path: Path, env: dict[str, str] | None = None) -> dict[str, object]:
    """原地重写一个受约束的文本证据文件，并返回字节变化摘要。"""
    raw = path.read_bytes()
    redacted = redact_bytes(raw, env)
    if redacted != raw:
        path.write_bytes(redacted)
    return {
        "path": redact_report_path(path, env),
        "bytes_before": len(raw),
        "bytes_after": len(redacted),
        "changed": redacted != raw,
    }


def redact_directory(
    root: Path,
    env: dict[str, str] | None = None,
    *,
    allow_missing: bool = False,
) -> dict[str, object]:
    """递归脱敏目录中的文本证据，跳过超过预算或无法安全读取的文件。

    CI 的证据目录可能因为更早的测试步骤失败而尚未创建。调用方使用
    ``allow_missing=True`` 时，缺失目录按零证据跳过；明确要求存在的调用方
    仍可通过默认严格模式得到 ``FileNotFoundError``。
    """
    if not root.is_dir():
        if allow_missing:
            return {
                "schema": "xduckdb.artifact-redaction/v1",
                "root": redact_report_path(root, env),
                "status": "missing",
                "files_scanned": 0,
                "files_changed": 0,
                "bytes_scanned": 0,
                "errors": [],
                "gate": "PASS",
            }
        raise FileNotFoundError(f"redaction root is not a directory: {root}")
    files = 0
    changed = 0
    bytes_scanned = 0
    errors: list[str] = []
    for path in sorted(root.rglob("*")):
        if not path.is_file() or not is_text_candidate(path):
            continue
        try:
            size = path.stat().st_size
            if size > MAX_FILE_BYTES:
                errors.append("file_too_large")
                continue
            if bytes_scanned + size > MAX_TOTAL_BYTES:
                errors.append("total_bytes_exceeded")
                break
            summary = redact_file(path, env)
            files += 1
            bytes_scanned += int(summary["bytes_before"])
            changed += int(summary["changed"])
        except OSError:
            errors.append("read_or_write_failed")
    return {
        "schema": "xduckdb.artifact-redaction/v1",
        "root": redact_report_path(root, env),
        "files_scanned": files,
        "files_changed": changed,
        "bytes_scanned": bytes_scanned,
        "errors": errors,
        "gate": "PASS" if not errors else "FAIL",
    }


def main(argv: list[str] | None = None) -> int:
    """执行 CI Artifact 目录脱敏并输出结构化摘要；任何失败都返回非零状态。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("roots", nargs="+", type=Path, help="需要在上传前脱敏的证据目录")
    args = parser.parse_args(argv)
    reports = [redact_directory(root, allow_missing=True) for root in args.roots]
    gate = "PASS" if all(report["gate"] == "PASS" for report in reports) else "FAIL"
    print(json.dumps({"gate": gate, "reports": reports}, ensure_ascii=True, indent=2, sort_keys=True))
    return 0 if gate == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
