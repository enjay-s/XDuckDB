#!/usr/bin/env python3
"""审计 GitHub Actions 中直接运行的 Python 脚本路径。"""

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


def find_python_script_commands(workflow_text: str) -> list[str]:
    """返回 workflow 中以文件路径方式执行的 tests Python 脚本。"""
    return sorted({match.group("path") for match in PYTHON_SCRIPT_PATTERN.finditer(workflow_text)})


def find_dotted_script_commands(workflow_text: str) -> list[str]:
    """返回被误写成点号文件名的直接脚本命令。"""
    return sorted({match.group("path") for match in DOTTED_SCRIPT_PATTERN.finditer(workflow_text)})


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
    return failures


def main() -> int:
    """解析当前 workflow 并核对 Python 脚本命令路径与 CI 接线，发现缺失或点号模块命令时返回 1。"""
    failures = audit_workflow_commands()
    if failures:
        print("workflow command audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    print("workflow command audit PASS: Python script paths exist")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
