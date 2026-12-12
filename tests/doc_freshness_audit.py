#!/usr/bin/env python3
"""审计文档中容易过期的“当前身份”表述。

历史 SHA、Run 和 Artifact 证据必须保留，但不能在非供应链主文档中被称为当前远端
HEAD 或当前已推送身份。最新身份统一由 release-readiness 与 supply-chain 维护。
"""

from __future__ import annotations

import re
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]

CURRENT_IDENTITY_PATTERN = re.compile(
    r"(?:当前(?:远端)?\s*(?:HEAD|代码身份|已推送[^。；\n]{0,12}身份)|"
    r"当前已推送并通过[^。；\n]{0,80}校验的代码身份是|"
    r"当前权威 CI 身份)"
)
HISTORICAL_MARKER_PATTERN = re.compile(
    r"(?:历史|上一|更早|旧 SHA|不能迁移|只绑定|Run\d+[^。；\n]{0,40}(?:基线|证据))"
)
SHA_PATTERN = re.compile(r"\b[0-9a-f]{7,40}\b")


def markdown_files(repo_root: Path) -> list[Path]:
    """返回需要检查当前身份表述的 Markdown 文件。"""
    return sorted(
        [
            *repo_root.glob("*.md"),
            *(repo_root / "docs").rglob("*.md"),
        ]
    )


def audit_current_identity_wording(repo_root: Path = REPO_ROOT) -> list[str]:
    """报告把旧 SHA 或旧 Run 称为当前身份的文档行。"""
    failures: list[str] = []
    canonical_owners = {
        Path("docs/release-readiness.md"),
        Path("docs/supply-chain.md"),
        Path("docs/dependency-manifest.json"),
    }
    historical_evidence_owners = {
        # 兼容性页按 R 编号保存 CI/Artifact 时间线；实时身份由两个 canonical owner 维护。
        Path("docs/compatibility.md"),
    }
    for markdown in markdown_files(repo_root):
        relative = markdown.relative_to(repo_root)
        if relative in canonical_owners:
            continue
        if relative in historical_evidence_owners:
            continue
        for line_number, line in enumerate(markdown.read_text(encoding="utf-8").splitlines(), start=1):
            if not CURRENT_IDENTITY_PATTERN.search(line):
                continue
            if not SHA_PATTERN.search(line):
                continue
            if HISTORICAL_MARKER_PATTERN.search(line):
                continue
            failures.append(
                f"{relative}:{line_number} uses stale current identity wording; "
                "point readers to docs/release-readiness.md or docs/supply-chain.md"
            )
    return failures


def main() -> int:
    """运行文档新鲜度审计，打印集中身份检查结果，并以 0 或 1 退出码表达 Gate 是否发现过期当前身份表述。"""
    failures = audit_current_identity_wording()
    if failures:
        print("doc freshness audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    print("doc freshness audit PASS: current identity wording is centralized")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
