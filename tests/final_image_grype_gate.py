#!/usr/bin/env python3
"""校验最终镜像 Grype 报告中的阻断级漏洞。"""

from __future__ import annotations

import json
import sys
from collections import Counter
from pathlib import Path
from typing import Iterable


BLOCKING_SEVERITIES = {"Critical", "High"}


def iter_matches(report: object) -> Iterable[dict[str, object]]:
    """返回 Grype JSON 中的 matches 列表。

    契约要求每条 match 都是对象。裸 null、字符串或数字会使报告结构不完整，
    调用方必须按报告损坏处理，不能把它们静默跳过。
    """
    if not isinstance(report, dict):
        raise ValueError("Grype report must be a JSON object")
    matches = report.get("matches")
    if not isinstance(matches, list):
        raise ValueError("Grype report missing matches array")
    for match in matches:
        if not isinstance(match, dict):
            raise ValueError("Grype match entry must be a JSON object")
        yield match


def summarize_blockers(report_path: Path) -> tuple[Counter[str], list[str]]:
    """统计漏洞等级，并返回 Critical/High 的精简描述。"""
    report = json.loads(report_path.read_text(encoding="utf-8"))
    severities: Counter[str] = Counter()
    blockers: list[str] = []
    for match in iter_matches(report):
        vulnerability = match.get("vulnerability")
        artifact = match.get("artifact")
        if not isinstance(vulnerability, dict):
            raise ValueError("Grype match is missing a vulnerability object")
        if not isinstance(artifact, dict):
            raise ValueError("Grype match is missing an artifact object")
        severity = str(vulnerability.get("severity", "Unknown"))
        severities[severity] += 1
        if severity in BLOCKING_SEVERITIES:
            fix = vulnerability.get("fix")
            fix_versions = []
            if isinstance(fix, dict) and isinstance(fix.get("versions"), list):
                fix_versions = [str(version) for version in fix["versions"]]
            blockers.append(
                " ".join(
                    [
                        severity,
                        str(vulnerability.get("id", "UNKNOWN")),
                        str(artifact.get("name", "unknown-package")),
                        str(artifact.get("version", "unknown-version")),
                        "fix=" + (",".join(fix_versions) if fix_versions else "unavailable"),
                    ]
                )
            )
    return severities, blockers


def main(argv: list[str]) -> int:
    """解析 Grype JSON 路径，按 Critical/High 阈值判定最终镜像门禁并返回 0 或 1。"""
    if len(argv) != 2:
        print("usage: final_image_grype_gate.py <final-image-grype.json>", file=sys.stderr)
        return 2

    try:
        report_path = Path(argv[1])
        severities, blockers = summarize_blockers(report_path)
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"final image Grype report gate ERROR: {error}", file=sys.stderr)
        return 2
    summary = " ".join(f"{severity}={severities.get(severity, 0)}" for severity in sorted(severities))
    print(f"final image grype severity summary: {summary}")
    if blockers:
        print("final image Critical/High vulnerability gate FAILED:", file=sys.stderr)
        for blocker in blockers:
            print(f"  {blocker}", file=sys.stderr)
        return 1

    print("final image Critical/High vulnerability gate PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
