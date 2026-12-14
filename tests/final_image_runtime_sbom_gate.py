#!/usr/bin/env python3
"""阻断最终镜像三份运行文件的 SBOM 摘要和指纹不一致。

该门禁只验证 SPDX 文件身份与同一镜像生成的指纹是否一致，不证明完整包归属、
依赖关系、漏洞状态或法律许可证已经被接受。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import stat
import sys
from pathlib import Path
from typing import Any


MAX_SPDX_BYTES = 32 * 1024 * 1024
MAX_FINGERPRINT_BYTES = 64 * 1024
MAX_FILES = 20000
RUNTIME_FILES = (
    "usr/local/bin/xduckdb-local-worker",
    "usr/local/lib/libduckdb.so",
    "usr/local/lib/httpfs.duckdb_extension",
)
SHA256_PATTERN = re.compile(r"[0-9a-f]{64}\Z")
FINGERPRINT_PATTERN = re.compile(r"([0-9a-f]{64}) [ *](/usr/local/\S+)\Z")


class GateError(ValueError):
    """输入结构或读取边界错误。"""


def sha256_bytes(raw: bytes) -> str:
    """计算门禁输入文件的 SHA256。"""
    return hashlib.sha256(raw).hexdigest()


def read_limited_bytes(
    path: Path, limit: int, budget_category: str = "input_budget_exceeded"
) -> bytes:
    """打开普通文件并最多读取limit+1字节，拒绝末级链接与读取期间身份漂移。

    使用非阻塞打开避免FIFO等待；父目录须由调用环境控制，不承诺拒绝父目录链接。
    预算在读取前和读取后均检查，同一描述符上的元数据前后必须一致。
    """
    if type(limit) is not int or limit <= 0:
        raise GateError("invalid_input_budget")
    try:
        descriptor = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    except OSError:
        raise GateError("invalid_input_file") from None
    try:
        before = os.fstat(descriptor)
        if not stat.S_ISREG(before.st_mode):
            raise GateError("invalid_input_file")
        if before.st_size < 0 or before.st_size > limit:
            raise GateError(budget_category)
        stream = os.fdopen(descriptor, "rb", buffering=0)
    except BaseException:
        os.close(descriptor)
        raise
    with stream:
        raw = stream.read(limit + 1)
        if len(raw) > limit:
            raise GateError(budget_category)
        after = os.fstat(stream.fileno())
        fields = ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns")
        if len(raw) != before.st_size or any(
            getattr(before, field) != getattr(after, field) for field in fields
        ):
            raise GateError("input_changed_during_read")
    return raw


def read_limited_json(path: Path, limit: int) -> Any:
    """通过统一有界入口读取JSON，拒绝重复键和非标准常量。"""
    raw = read_limited_bytes(path, limit)

    def reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        """在 JSON 对象解析阶段发现重复键时拒绝该 SBOM 输入。"""
        result: dict[str, Any] = {}
        for key, value in pairs:
            if key in result:
                raise GateError("duplicate_json_key")
            result[key] = value
        return result

    def reject_constant(value: str) -> None:
        """拒绝 JSON 标准之外的 NaN 和 Infinity 常量。"""
        raise GateError("invalid_json_constant")

    try:
        return json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=reject_duplicate_keys,
            parse_constant=reject_constant,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise GateError("invalid_json") from error


def parse_fingerprints(raw: bytes) -> dict[str, str]:
    """解析镜像运行文件 SHA256 指纹，拒绝缺失、重复和占位摘要。"""
    if len(raw) > MAX_FINGERPRINT_BYTES:
        raise GateError("fingerprint_budget_exceeded")
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as error:
        raise GateError("invalid_fingerprint") from error

    fingerprints: dict[str, str] = {}
    target_paths = {"/" + name for name in RUNTIME_FILES}
    for line in text.splitlines():
        match = FINGERPRINT_PATTERN.fullmatch(line.strip())
        if match is None:
            fields = line.split()
            if len(fields) >= 2 and fields[-1] in target_paths:
                raise GateError("invalid_runtime_fingerprint")
            continue
        digest, absolute_path = match.groups()
        name = absolute_path.lstrip("/")
        if name not in RUNTIME_FILES:
            continue
        if digest == "0" * 64:
            raise GateError("placeholder_runtime_fingerprint")
        if name in fingerprints:
            raise GateError("duplicate_runtime_fingerprint")
        fingerprints[name] = digest

    if set(fingerprints) != set(RUNTIME_FILES):
        raise GateError("missing_runtime_fingerprint")
    return fingerprints


def normalize_file_name(name: Any) -> str:
    """把 SPDX 常见绝对路径和 ./ 前缀统一为仓库内相对路径表示。"""
    if not isinstance(name, str) or not name or len(name) > 1024:
        raise GateError("invalid_spdx_file_name")
    if name.startswith("./"):
        name = name[2:]
    if name.startswith("/"):
        name = name[1:]
    if "\x00" in name or ".." in name.split("/"):
        raise GateError("invalid_spdx_file_name")
    return name


def audit(spdx: dict[str, Any], fingerprints: dict[str, str]) -> dict[str, Any]:
    """核对三份运行文件在 SPDX 中唯一存在且 SHA256 与镜像指纹一致。"""
    if not isinstance(spdx, dict) or spdx.get("spdxVersion") != "SPDX-2.3":
        raise GateError("invalid_spdx_document")
    files = spdx.get("files")
    if not isinstance(files, list) or len(files) > MAX_FILES:
        raise GateError("invalid_or_oversize_file_list")

    targets: dict[str, list[dict[str, Any]]] = {name: [] for name in RUNTIME_FILES}
    seen_ids: set[str] = set()
    for item in files:
        if not isinstance(item, dict):
            raise GateError("invalid_spdx_file_entry")
        spdx_id = item.get("SPDXID")
        if not isinstance(spdx_id, str) or not re.fullmatch(
            r"SPDXRef-[A-Za-z0-9.-]+", spdx_id
        ):
            raise GateError("invalid_spdx_file_id")
        if spdx_id in seen_ids:
            raise GateError("duplicate_spdx_file_id")
        seen_ids.add(spdx_id)
        name = normalize_file_name(item.get("fileName"))
        if name in targets:
            targets[name].append(item)

    findings: list[dict[str, str]] = []
    bound: dict[str, str] = {}
    for name in RUNTIME_FILES:
        entries = targets[name]
        reasons: set[str] = set()
        if not entries:
            reasons.add("missing_runtime_file")
        elif len(entries) != 1:
            reasons.add("duplicate_runtime_file")
        else:
            checksums = entries[0].get("checksums")
            if not isinstance(checksums, list) or len(checksums) > 16:
                reasons.add("invalid_checksum_list")
            else:
                algorithms: set[str] = set()
                sha256_value: str | None = None
                for checksum in checksums:
                    if not isinstance(checksum, dict):
                        reasons.add("invalid_checksum_entry")
                        continue
                    algorithm = checksum.get("algorithm")
                    value = checksum.get("checksumValue")
                    if not isinstance(algorithm, str) or not algorithm:
                        reasons.add("invalid_checksum_algorithm")
                        continue
                    if algorithm in algorithms:
                        reasons.add("duplicate_checksum_algorithm")
                    algorithms.add(algorithm)
                    if not isinstance(value, str) or not value:
                        reasons.add("invalid_checksum_value")
                        continue
                    if value == "0" * len(value):
                        reasons.add("placeholder_checksum")
                    if algorithm == "SHA256":
                        if SHA256_PATTERN.fullmatch(value) is None:
                            reasons.add("invalid_sha256")
                        elif value != fingerprints[name]:
                            reasons.add("runtime_sha256_mismatch")
                        else:
                            sha256_value = value
                if "SHA256" not in algorithms:
                    reasons.add("missing_sha256")
                if not reasons and sha256_value is not None:
                    bound[name] = sha256_value

        for reason in sorted(reasons):
            findings.append({"file": name, "category": reason})

    return {
        "schema": "xduckdb.final-image-runtime-sbom-gate/v1",
        "gate": "PASS_RUNTIME_SBOM_IDENTITY" if not findings else "FAIL_RUNTIME_SBOM_IDENTITY",
        "files_required": len(RUNTIME_FILES),
        "files_bound": len(bound),
        "sha256": bound,
        "findings": findings,
        "boundary": "只核对运行文件摘要身份，不证明完整包归属、依赖关系或许可证接受",
    }


def main() -> int:
    """读取 SPDX 与指纹并输出固定 schema 的门禁结果。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--spdx", required=True, type=Path)
    parser.add_argument("--fingerprints", required=True, type=Path)
    args = parser.parse_args()

    try:
        spdx = read_limited_json(args.spdx, MAX_SPDX_BYTES)
        fingerprints = parse_fingerprints(read_limited_bytes(
            args.fingerprints, MAX_FINGERPRINT_BYTES, "fingerprint_budget_exceeded"
        ))
        summary = audit(spdx, fingerprints)
        code = 0 if summary["gate"] == "PASS_RUNTIME_SBOM_IDENTITY" else 1
    except GateError as error:
        summary = {
            "schema": "xduckdb.final-image-runtime-sbom-gate/v1",
            "gate": "ERROR",
            "error_category": str(error),
        }
        code = 2
    except OSError:
        summary = {
            "schema": "xduckdb.final-image-runtime-sbom-gate/v1",
            "gate": "ERROR",
            "error_category": "input_read_error",
        }
        code = 2

    print(json.dumps(summary, ensure_ascii=False, sort_keys=True, indent=2))
    return code


if __name__ == "__main__":
    sys.exit(main())
