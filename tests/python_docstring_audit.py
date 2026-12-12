#!/usr/bin/env python3
"""审计测试和部署脚本的企业级文档字符串覆盖。

该 Gate 只检查文档字符串是否存在并提供非复述性语义，不替代 Python 测试、
真实 HTTP/Compose 验证或代码审查。模块、类和函数的说明需要覆盖职责、
生命周期、副作用或测试合同中的至少一项关键信息。
"""

from __future__ import annotations

import argparse
import ast
import sys
from dataclasses import dataclass
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
SCAN_ROOTS = ("tests", "deploy")
SKIP_DIRS = {"__pycache__", ".pytest_cache", "node_modules"}


@dataclass(frozen=True)
class DocumentedObject:
    """一个缺少有效文档字符串的 Python 定义。"""

    path: Path
    lineno: int
    kind: str
    name: str


def iter_python_files(repo_root: Path = REPO_ROOT) -> list[Path]:
    """返回受合同约束的 Python 文件，排除缓存和生成目录。"""
    files: list[Path] = []
    for root_name in SCAN_ROOTS:
        root = repo_root / root_name
        for path in sorted(root.rglob("*.py")):
            if any(part in SKIP_DIRS for part in path.parts):
                continue
            files.append(path)
    return files


def has_meaningful_docstring(node: ast.AST) -> bool:
    """判断文档字符串是否足够说明语义，而不是重复对象名。"""
    docstring = ast.get_docstring(node, clean=True)
    if docstring is None:
        return False
    text = " ".join(docstring.split())
    if len(text) < 12:
        return False
    name = getattr(node, "name", "")
    normalized = text.strip(".:。：: ")
    if normalized == name:
        return False
    placeholder_markers = (
        "辅助逻辑",
        "场景的行为合同",
        "明确输入、输出和资源副作用",
        "明确输入、副作用和失败语义",
        "初始化对象并保存该测试场景所需的状态、锁或记录器",
        "执行目标测试或进程流程",
    )
    if any(marker in text for marker in placeholder_markers):
        return False
    return True


def audit_file(path: Path) -> list[DocumentedObject]:
    """审计单个 Python 文件中的模块、类和函数文档字符串。"""
    source = path.read_text(encoding="utf-8")
    tree = ast.parse(source, filename=str(path))
    failures: list[DocumentedObject] = []

    if not has_meaningful_docstring(tree):
        failures.append(DocumentedObject(path, 1, "module", path.name))

    class DefinitionVisitor(ast.NodeVisitor):
        """按类作用域收集定义，并把嵌套函数与类方法区分开。"""

        def __init__(self) -> None:
            """初始化类和函数作用域栈，用于准确报告方法与嵌套 helper。"""
            self.class_stack: list[str] = []
            self.function_stack: list[str] = []

        def visit_ClassDef(self, node: ast.ClassDef) -> None:
            """审计类说明后继续检查类体中的方法。"""
            if not has_meaningful_docstring(node):
                failures.append(DocumentedObject(path, node.lineno, "class", node.name))
            self.class_stack.append(node.name)
            self.generic_visit(node)
            self.class_stack.pop()

        def visit_FunctionDef(self, node: ast.FunctionDef) -> None:
            """检查同步函数、方法和嵌套 helper 的说明合同。"""
            self._visit_function(node)

        def visit_AsyncFunctionDef(self, node: ast.AsyncFunctionDef) -> None:
            """检查异步函数、方法和嵌套 helper 的说明合同。"""
            self._visit_function(node)

        def _visit_function(self, node: ast.FunctionDef | ast.AsyncFunctionDef) -> None:
            """校验函数说明，再继续检查其内部嵌套定义。"""
            is_test = node.name.startswith("test_")
            has_docstring = ast.get_docstring(node, clean=True) is not None
            if has_docstring and not has_meaningful_docstring(node):
                kind = "method" if self.class_stack and not self.function_stack else "function"
                failures.append(DocumentedObject(path, node.lineno, kind, node.name))
            elif not has_docstring and not is_test:
                kind = "method" if self.class_stack and not self.function_stack else "function"
                failures.append(DocumentedObject(path, node.lineno, kind, node.name))
            self.function_stack.append(node.name)
            self.generic_visit(node)
            self.function_stack.pop()

    DefinitionVisitor().visit(tree)

    return failures


def audit_repository(repo_root: Path) -> list[DocumentedObject]:
    """扫描全部受约束目录，并返回缺少有效说明的定义。"""
    failures: list[DocumentedObject] = []
    for path in iter_python_files(repo_root):
        failures.extend(audit_file(path))
    return failures


def main(argv: list[str] | None = None) -> int:
    """执行 CLI 审计并输出可定位的失败列表。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=REPO_ROOT,
        help="仓库根目录，默认使用脚本所在仓库",
    )
    args = parser.parse_args(argv)

    failures = audit_repository(args.repo_root)
    if failures:
        print("python docstring audit FAILED:", file=sys.stderr)
        for item in failures:
            relative = item.path.relative_to(args.repo_root)
            print(
                f"  {relative}:{item.lineno} {item.kind} {item.name} "
                "缺少有效文档字符串",
                file=sys.stderr,
            )
        return 1

    file_count = len(iter_python_files(args.repo_root))
    print(f"python docstring audit PASS: {file_count} files")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
