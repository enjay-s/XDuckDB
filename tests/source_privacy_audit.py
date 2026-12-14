#!/usr/bin/env python3
"""阻断公开源码中的高置信凭据形态和个人目录；只输出脱敏定位。

默认扫描 Git 索引 blob，即待提交内容。--worktree 预检已跟踪和未忽略的新文件。
子模块内容、历史提交说明、压缩或加密载荷和任意私有业务代码不在本工具保证范围内。
"""

from __future__ import annotations

import argparse
import json
import os
import re
import stat
import subprocess
from pathlib import Path, PurePosixPath
from typing import Iterator


REPO_ROOT = Path(__file__).resolve().parents[1]
MAX_FILE_BYTES = 16 * 1024 * 1024
MAX_TOTAL_BYTES = 128 * 1024 * 1024
MAX_FILES = 20000
MAX_FINDINGS = 100
RULES = {
    "private_key": re.compile(
        rb"-----BEGIN (?:RSA |EC |OPENSSH |DSA |ENCRYPTED |PGP )?PRIVATE KEY(?: BLOCK)?-----"
    ),
    "aws_access_key": re.compile(rb"(?<![A-Za-z0-9])(?:AKIA|ASIA)[A-Z0-9]{16}(?![A-Za-z0-9])"),
    "github_token": re.compile(rb"(?<![A-Za-z0-9_])gh[pousr]_[A-Za-z0-9]{36,}(?![A-Za-z0-9_])"),
    "github_fine_grained_token": re.compile(
        rb"(?<![A-Za-z0-9_])github_pat_[A-Za-z0-9_]{40,}(?![A-Za-z0-9_])"
    ),
    "slack_token": re.compile(rb"(?<![A-Za-z0-9])xox[baprs]-[A-Za-z0-9-]{20,}"),
    "credential_url": re.compile(
        rb"(?i)\b(?:https?|ftp)://[A-Za-z0-9_.%+-]+:[A-Za-z0-9_.%+~=-]+@"
    ),
    "home_path": re.compile(
        rb"/(?:(?:data[0-9]+/)?home|Users)/[A-Za-z0-9_.-]+(?:/[^\s\"'`<>]*)?"
    ),
    "windows_home_path": re.compile(
        rb"(?i)[A-Z]:[\\/]+Users[\\/]+[A-Za-z0-9_.-]+(?:[\\/]+[^\s\"'`<>]*)?"
    ),
}


class AuditError(RuntimeError):
    """携带安全错误类别，不保存 Git stderr、凭据或本机绝对路径。"""


def safe_path(name: str) -> str:
    """遮盖文件名自身的敏感形态，并限制输出长度；控制字符交给 JSON 转义。"""
    data = name.encode("utf-8", errors="surrogateescape")
    for pattern in RULES.values():
        data = pattern.sub(b"[REDACTED]", data)
    return data.decode("utf-8", errors="replace")[:200]


def scan_views(data: bytes) -> Iterator[bytes]:
    """逐一提供原始字节与文件起点对齐的 UTF-16/32 视图，不拼接真实 NUL。"""
    yield data
    if b"\x00" in data:
        for encoding in ("utf-16le", "utf-16be", "utf-32le", "utf-32be"):
            # 解码去除编码填充，但保留 U+0000；非法序列用替代字符隔开而非删除。
            # 逐一生成，避免同时保留四份解码副本。
            yield data.decode(encoding, errors="replace").encode("utf-8")


def iter_findings(name: str, data: bytes) -> Iterator[dict]:
    """扫描原始与宽字符视图；行号按命中视图换行计算，绝不返回命中原文。"""
    redacted_name = safe_path(name)
    for content in scan_views(data):
        for rule, pattern in RULES.items():
            previous_end, line = 0, 1
            for match in pattern.finditer(content):
                line += content.count(b"\n", previous_end, match.start())
                previous_end = match.start()
                yield {"path": redacted_name, "line": line, "rule": rule}


def scan_bytes(name: str, data: bytes) -> list[dict]:
    """为聚焦样本返回全部命中；仓库扫描使用迭代器约束诊断内存。"""
    return list(iter_findings(name, data))


def git_bytes(root: Path, arguments: list[str]) -> bytes:
    """有超时地调用只读 Git，失败时丢弃底层 stderr 和命令路径。"""
    try:
        result = subprocess.run(
            ["git", "-C", str(root), *arguments],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
            timeout=30,
        )
    except (OSError, subprocess.SubprocessError):
        raise AuditError("git_failure") from None
    return result.stdout


def index_entries(root: Path) -> list[tuple[str, str, str]]:
    """解析 NUL 分隔的索引记录，拒绝未解决冲突、异常对象 ID 或未知文件模式。"""
    if git_bytes(root, ["rev-parse", "--show-prefix"]).strip():
        raise AuditError("not_repository_root")
    entries = []
    for record in git_bytes(root, ["ls-files", "--stage", "-z"]).split(b"\x00"):
        if not record:
            continue
        fields, separator, path = record.partition(b"\t")
        match = re.fullmatch(rb"(100644|100755|120000|160000) ([0-9a-f]{40}|[0-9a-f]{64}) 0", fields)
        if not separator or not path or match is None:
            raise AuditError("invalid_or_unmerged_index")
        entries.append((
            match.group(1).decode("ascii"),
            match.group(2).decode("ascii"),
            path.decode("utf-8", errors="surrogateescape"),
        ))
        if len(entries) > MAX_FILES:
            raise AuditError("too_many_files")
    return entries


def untracked_paths(root: Path) -> list[str]:
    """仅枚举未被忽略的新文件；本地受控凭据和构建缓存不进入预检范围。"""
    names = git_bytes(root, ["ls-files", "--others", "--exclude-standard", "-z"])
    paths = [name.decode("utf-8", errors="surrogateescape") for name in names.split(b"\x00") if name]
    if len(paths) > MAX_FILES:
        raise AuditError("too_many_files")
    return paths


def read_index_blob(root: Path, oid: str) -> bytes:
    """先核对 blob 大小再加载内容，避免用巨大文件拖垮 CI 或跳过检查。"""
    try:
        size = int(git_bytes(root, ["cat-file", "-s", oid]))
    except ValueError:
        raise AuditError("invalid_blob_size") from None
    if size < 0 or size > MAX_FILE_BYTES:
        raise AuditError("file_too_large")
    content = git_bytes(root, ["cat-file", "blob", oid])
    if len(content) != size:
        raise AuditError("blob_size_changed")
    return content


def read_worktree_file(root: Path, name: str) -> bytes:
    """通过目录句柄逐层拒绝链接，最终链接只扫描目标文字，不读取外部文件。"""
    relative = PurePosixPath(name)
    if relative.is_absolute() or ".." in relative.parts or not relative.parts:
        raise AuditError("unsafe_path")
    directory = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
    try:
        for part in relative.parts[:-1]:
            try:
                child = os.open(
                    part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=directory
                )
            except OSError:
                raise AuditError("unsafe_parent") from None
            os.close(directory)
            directory = child
        identity = os.stat(relative.name, dir_fd=directory, follow_symlinks=False)
        if stat.S_ISLNK(identity.st_mode):
            content = os.fsencode(os.readlink(relative.name, dir_fd=directory))
        else:
            descriptor = os.open(
                relative.name,
                os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK,
                dir_fd=directory,
            )
            with os.fdopen(descriptor, "rb") as stream:
                identity = os.fstat(stream.fileno())
                if not stat.S_ISREG(identity.st_mode):
                    raise AuditError("not_regular_file")
                if identity.st_size > MAX_FILE_BYTES:
                    raise AuditError("file_too_large")
                content = stream.read(MAX_FILE_BYTES + 1)
    finally:
        os.close(directory)
    if len(content) > MAX_FILE_BYTES:
        raise AuditError("file_too_large")
    return content


def audit_repository(root: Path, worktree: bool = False) -> dict:
    """扫描固定输入来源；任何遗漏、超限或读取失败都阻断，并保持明细有界。"""
    report = {
        "schema": "xduckdb.source-privacy-audit/v1",
        "source": "worktree" if worktree else "index",
        "files_scanned": 0,
        "bytes_scanned": 0,
        "excluded_gitlinks": 0,
        "finding_count": 0,
        "error_count": 0,
        "findings": [],
        "errors": [],
        "rules": list(RULES),
        "gate": "FAIL",
    }
    entries = index_entries(root)
    if worktree:
        entries.extend(("100644", "", name) for name in untracked_paths(root))
    if len(entries) > MAX_FILES:
        raise AuditError("too_many_files")
    for mode, oid, name in entries:
        try:
            if mode == "160000":
                # 子模块源码不在范围内，但目录名仍是当前仓库公开内容。
                report["excluded_gitlinks"] += 1
                content = b""
            else:
                content = read_worktree_file(root, name) if worktree else read_index_blob(root, oid)
                report["bytes_scanned"] += len(content)
                if report["bytes_scanned"] > MAX_TOTAL_BYTES:
                    raise AuditError("total_bytes_exceeded")
                report["files_scanned"] += 1
            for location, data in [("path", os.fsencode(name)), ("content", content)]:
                for finding in iter_findings(name, data):
                    finding["location"] = location
                    report["finding_count"] += 1
                    if len(report["findings"]) < MAX_FINDINGS:
                        report["findings"].append(finding)
        except (OSError, AuditError) as error:
            report["error_count"] += 1
            if len(report["errors"]) < MAX_FINDINGS:
                report["errors"].append({
                    "path": safe_path(name),
                    "category": str(error) if isinstance(error, AuditError) else "read_failure",
                })
            # 总量超限后不能继续读取余下文件；其他错误仍可收集有界诊断。
            if report["bytes_scanned"] > MAX_TOTAL_BYTES:
                break
    if not report["files_scanned"] and not report["error_count"]:
        report["error_count"] = 1
        report["errors"].append({"category": "empty_scope"})
    if report["files_scanned"] and not report["finding_count"] and not report["error_count"]:
        report["gate"] = "PASS_LIMITED_SCOPE"
    return report


def main(argv: list[str] | None = None) -> int:
    """执行离线审计并输出脱敏 JSON；命中或无法完成扫描均返回非零退出码。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT, help="目标仓库根目录")
    parser.add_argument("--worktree", action="store_true", help="扫描工作树及未忽略的新文件")
    args = parser.parse_args(argv)
    try:
        report = audit_repository(args.repo_root, args.worktree)
    except (OSError, AuditError):
        report = {"gate": "FAIL", "error_count": 1, "errors": [{"category": "scope_unavailable"}]}
    print(json.dumps(report, ensure_ascii=True, sort_keys=True, indent=2))
    return 0 if report["gate"] == "PASS_LIMITED_SCOPE" else 1


if __name__ == "__main__":
    raise SystemExit(main())
