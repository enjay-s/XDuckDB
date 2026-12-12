#!/usr/bin/env python3
"""审计 GitHub Actions Python 脚本路径与外部 Action 固定 SHA 合同。"""

from __future__ import annotations

import re
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
WORKFLOW_PATH = REPO_ROOT / ".github" / "workflows" / "build.yml"
PYTHON_SCRIPT_PATTERN = re.compile(
    r"(?:^|[\s;|&])python3\s+(?P<path>tests/[A-Za-z0-9_./-]+\.py)\b",
    re.MULTILINE,
)
DOTTED_SCRIPT_PATTERN = re.compile(
    r"(?:^|[\s;|&])python3\s+(?P<path>tests\.[A-Za-z0-9_]+\.py)\b",
    re.MULTILINE,
)
ACTION_USE_PATTERN = re.compile(
    r"^\s*(?:-\s*)?uses:\s*(?P<reference>[^\s#]+)",
    re.MULTILINE,
)
PINNED_SHA_PATTERN = re.compile(r"^[0-9a-f]{40}$")


def find_python_script_commands(workflow_text: str) -> list[str]:
    """返回 workflow 中以文件路径方式执行的 tests Python 脚本。"""
    return sorted({match.group("path") for match in PYTHON_SCRIPT_PATTERN.finditer(workflow_text)})


def find_dotted_script_commands(workflow_text: str) -> list[str]:
    """返回被误写成点号文件名的直接脚本命令。"""
    return sorted({match.group("path") for match in DOTTED_SCRIPT_PATTERN.finditer(workflow_text)})


def find_unpinned_action_uses(workflow_text: str) -> list[str]:
    """返回未固定到完整 commit SHA 的外部 GitHub Action 引用。"""
    failures: list[str] = []
    for line_number, line in enumerate(workflow_text.splitlines(), start=1):
        stripped = line.lstrip()
        if stripped.startswith("#"):
            continue
        match = ACTION_USE_PATTERN.search(line)
        if match is None:
            continue
        reference = match.group("reference")
        if reference.startswith("./") or reference.startswith("docker://"):
            continue
        if "@" not in reference:
            failures.append(f"line {line_number}: {reference} is missing a version ref")
            continue
        action, _, version = reference.rpartition("@")
        if not PINNED_SHA_PATTERN.fullmatch(version):
            failures.append(
                f"line {line_number}: {action}@{version} must use a full 40-character commit SHA"
            )
    return failures


def audit_workflow_commands(workflow_path: Path = WORKFLOW_PATH) -> list[str]:
    """核对所有直接脚本路径都存在，避免把脚本路径误写成点号模块名。"""
    workflow_text = workflow_path.read_text(encoding="utf-8")
    failures: list[str] = []
    for script_path in find_dotted_script_commands(workflow_text):
        failures.append(
            f"{workflow_path.relative_to(REPO_ROOT)} uses dotted script path {script_path}; "
            "use tests/<script>.py for direct execution"
        )
    for script_path in find_python_script_commands(workflow_text):
        if not (REPO_ROOT / script_path).is_file():
            failures.append(f"{workflow_path.relative_to(REPO_ROOT)} references missing script {script_path}")
    for action_failure in find_unpinned_action_uses(workflow_text):
        failures.append(
            f"{workflow_path.relative_to(REPO_ROOT)} has unpinned action use {action_failure}"
        )
    return failures


def audit_all_workflows() -> list[str]:
    """核对 `.github/workflows` 下全部 workflow 的脚本路径和 Action pin。"""
    workflow_dir = REPO_ROOT / ".github" / "workflows"
    failures: list[str] = []
    for workflow_path in sorted(workflow_dir.glob("*.yml")) + sorted(workflow_dir.glob("*.yaml")):
        failures.extend(audit_workflow_commands(workflow_path))
    return failures


def main() -> int:
    """解析全部 workflow 并核对脚本路径与 Action pin，发现违规时返回 1。"""
    failures = audit_all_workflows()
    if failures:
        print("workflow command audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    print("workflow command audit PASS: Python script paths exist and external actions are SHA-pinned")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
