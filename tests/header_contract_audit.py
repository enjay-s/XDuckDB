#!/usr/bin/env python3
"""审计高风险头文件函数原型的注释覆盖。

合同关键词审计聚焦少数关键入口；本检查用保守的作用域解析补充结构性覆盖，防止新增
协议、资源、并发或生命周期入口遗漏函数级合同。扫描只接受命名空间、类或结构体作用域
中以分号结束的原型，不把内联函数体中的局部变量、控制语句和深层分号误判为声明。
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
SRC_ROOT = REPO_ROOT / "src"

CONTROL_WORDS = {
    "if",
    "for",
    "while",
    "switch",
    "catch",
    "return",
    "sizeof",
    "decltype",
    "static_cast",
    "dynamic_cast",
    "reinterpret_cast",
    "const_cast",
}

RISK_SIGNATURE_PATTERN = re.compile(
    r"string_view|yyjson|duckdb_|DuckDB|RemotePage|Http|httplib|curl|FILE\s*\*|"
    r"void\s*\*|std::(?:unique|shared|weak)_ptr|std::span|Connection|Appender|"
    r"Buffer|Page|Chunk|Block|Memory|Result|Task|Exchange|Scan|Pipeline|Stream|"
    r"Client|Node|Secret|Token|JWT|Tls|SSL|Socket|Request|Response",
    re.IGNORECASE,
)
RISK_NAME_PATTERN = re.compile(
    r"(?i)(decode|encode|parse|fetch|read|write|push|pop|apply|update|step|cancel|"
    r"stop|submit|start|open|close|destroy|release|load|scan|connect|announce|"
    r"authenticate|acknowledge|reset|flush|drain|wait|work|run|execute|bind|map|"
    r"convert|build|create|register|serve|handle|send|receive|retry|abort|fail|"
    r"reserve|allocate|free|spill)"
)
FUNCTION_NAME_PATTERN = re.compile(
    r"(?P<name>~?[A-Za-z_]\w*|operator\s*[^\s(]+)\s*(?:<[^<>]*>)?\s*\("
)
CLASS_NAME_PATTERN = re.compile(r"\b(?:class|struct|union)\s+([A-Za-z_]\w*)")


@dataclass(frozen=True)
class HeaderDeclaration:
    """保存头文件原型、风险级别、行号和是否已有合同覆盖。"""
    path: Path
    line: int
    name: str
    signature: str
    risk: bool
    direct_documented: bool
    class_documented: bool
    class_name: str | None


def mask_comments(source: str) -> str:
    """屏蔽注释和字符串内容并保留换行，便于按原始行号做作用域解析。"""
    characters: list[str] = []
    index = 0
    state = "code"
    while index < len(source):
        char = source[index]
        next_char = source[index + 1] if index + 1 < len(source) else ""

        if state == "code":
            if char == '"':
                state = "string"
                characters.append(char)
            elif char == "'":
                state = "char"
                characters.append(char)
            elif char == "/" and next_char == "/":
                characters.extend("  ")
                index += 2
                state = "line_comment"
                continue
            elif char == "/" and next_char == "*":
                characters.extend("  ")
                index += 2
                state = "block_comment"
                continue
            else:
                characters.append(char)
        elif state == "line_comment":
            if char == "\n":
                state = "code"
                characters.append(char)
            else:
                characters.append(" ")
        elif state == "block_comment":
            if char == "*" and next_char == "/":
                characters.extend("  ")
                index += 2
                state = "code"
                continue
            characters.append("\n" if char == "\n" else " ")
        elif state in {"string", "char"}:
            quote = '"' if state == "string" else "'"
            if char == "\\" and index + 1 < len(source):
                escaped = source[index + 1]
                characters.append("\n" if char == "\n" else " ")
                characters.append("\n" if escaped == "\n" else " ")
                index += 2
                continue
            if char == quote:
                state = "code"
                characters.append(" ")
            else:
                characters.append("\n" if char == "\n" else " ")
        index += 1
    return "".join(characters)


def matching_parenthesis(text: str, open_index: int) -> int | None:
    """返回与 open_index 处左括号匹配的右括号位置。"""
    depth = 0
    for index in range(open_index, len(text)):
        if text[index] == "(":
            depth += 1
        elif text[index] == ")":
            depth -= 1
            if depth == 0:
                return index
    return None


def declaration_suffix_is_valid(suffix: str) -> bool:
    """判断右括号后的内容是否属于函数声明后缀。"""
    normalized = re.sub(r"\s+", " ", suffix).strip()
    if "{" in normalized or "}" in normalized:
        return False
    return re.fullmatch(
        r"(?:(?:const|volatile|noexcept|override|final|&|&&)\s*|"
        r"->\s*[A-Za-z_][\w:<>*&\[\]\s]*?\s*|"
        r"=\s*(?:default|delete|0)\s*|"
        r"\[\[[^\]]*\]\]\s*)*",
        normalized,
    ) is not None


def find_declaration_candidate(statement: str) -> tuple[int, int, str, str] | None:
    """从浅作用域语句中识别函数原型，返回名称位置、参数括号位置、名称和签名。"""
    candidates: list[tuple[int, int, str, str]] = []
    for match in FUNCTION_NAME_PATTERN.finditer(statement):
        name = re.sub(r"\s+", "", match.group("name"))
        if name in CONTROL_WORDS or name.startswith("operator") and name not in {"operator=", "operator()", "operator[]"}:
            if not name.startswith("operator"):
                continue
        name_start = match.start("name")
        open_index = match.end() - 1
        close_index = matching_parenthesis(statement, open_index)
        if close_index is None:
            continue
        if not declaration_suffix_is_valid(statement[close_index + 1:]):
            continue
        prefix = statement[:name_start]
        if "=" in prefix:
            continue
        signature_start = max(0, name_start - 160)
        signature = re.sub(
            r"\s+",
            " ",
            statement[signature_start : close_index + 1] + statement[close_index + 1 :],
        ).strip()
        candidates.append((name_start, match.start("name"), name, signature))

    if not candidates:
        return None
    selected = max(candidates, key=lambda item: item[0])
    name_start, name_match_start, name, signature = selected
    prefix_before_name = statement[:name_start]
    if re.search(r"\b(?:return|throw|new|delete|sizeof|decltype)\s*$", prefix_before_name):
        return None
    return selected


def preceding_comment(lines: list[str], line_index: int) -> bool:
    """检查声明附近是否存在直接附着的注释块。"""
    index = line_index - 1
    checked = 0
    while index >= 0 and checked < 12:
        stripped = lines[index].strip()
        if not stripped:
            return False
        if stripped.startswith(("//", "/*", "*")):
            return True
        if stripped.endswith(";"):
            return False
        index -= 1
        checked += 1
    return False


def class_comment_for_line(lines: list[str], class_line_index: int) -> bool:
    """检查类或结构体声明上方是否有类型级合同注释。"""
    index = class_line_index - 1
    while index >= 0 and not lines[index].strip():
        index -= 1
    return index >= 0 and lines[index].strip().startswith(("//", "/*", "*"))


def parse_header(path: Path, src_root: Path = SRC_ROOT) -> list[HeaderDeclaration]:
    """解析一个头文件，只返回类、结构体或命名空间浅作用域中的函数原型。"""
    source = path.read_text(encoding="utf-8")
    masked = mask_comments(source)
    lines = source.splitlines()
    declarations: list[HeaderDeclaration] = []

    brace_stack: list[dict[str, object]] = []
    paren_depth = 0
    bracket_depth = 0
    statement_start = 0

    for index, char in enumerate(masked):
        if char == "(":
            paren_depth += 1
        elif char == ")":
            paren_depth = max(0, paren_depth - 1)
        elif char == "[":
            bracket_depth += 1
        elif char == "]":
            bracket_depth = max(0, bracket_depth - 1)
        elif char == "{":
            boundary = max(
                masked.rfind(";", 0, index),
                masked.rfind("}", 0, index),
                masked.rfind("{", 0, index),
            )
            prefix = masked[boundary + 1 : index]
            class_match = CLASS_NAME_PATTERN.search(prefix)
            if class_match:
                kind = "type"
                class_name = class_match.group(1)
            elif re.search(r"\bnamespace\b", prefix):
                kind = "namespace"
                class_name = None
            else:
                kind = "block"
                class_name = None
            line_number = masked.count("\n", 0, index) + 1
            brace_stack.append(
                {
                    "kind": kind,
                    "name": class_name,
                    "line": line_number,
                    "start": index,
                }
            )
        elif char == "}":
            if brace_stack:
                brace_stack.pop()
        elif char == ";" and paren_depth == 0 and bracket_depth == 0:
            scope_kind = brace_stack[-1]["kind"] if brace_stack else "global"
            if scope_kind in {"global", "namespace", "type"}:
                statement = masked[statement_start:index]
                candidate = find_declaration_candidate(statement)
                if candidate is not None:
                    _, name_match_start, name, signature = candidate
                    absolute_name_position = statement_start + name_match_start
                    line_index = source.count("\n", 0, absolute_name_position)
                    class_frame = next(
                        (frame for frame in reversed(brace_stack) if frame["kind"] == "type"),
                        None,
                    )
                    class_name = str(class_frame["name"]) if class_frame else None
                    class_line = int(class_frame["line"]) - 1 if class_frame else -1
                    direct = preceding_comment(lines, line_index)
                    class_documented = bool(
                        class_frame and class_comment_for_line(lines, class_line)
                    )
                    risk = bool(
                        RISK_SIGNATURE_PATTERN.search(signature)
                        or RISK_NAME_PATTERN.search(name)
                    )
                    declarations.append(
                        HeaderDeclaration(
                            path=path.relative_to(src_root),
                            line=line_index + 1,
                            name=name,
                            signature=signature,
                            risk=risk,
                            direct_documented=direct,
                            class_documented=class_documented,
                            class_name=class_name,
                        )
                    )
            statement_start = index + 1

    return declarations


def audit_headers(repo_root: Path = REPO_ROOT) -> tuple[list[str], int, int, int]:
    """审计仓根下 ``src`` 中的头文件，返回失败项和声明/风险/已覆盖数量。"""
    failures: list[str] = []
    declarations: list[HeaderDeclaration] = []
    source_root = repo_root / "src"
    for header in sorted(source_root.rglob("*.hpp")) if source_root.is_dir() else []:
        declarations.extend(parse_header(header, repo_root))

    risk_count = 0
    documented_count = 0
    for declaration in declarations:
        if not declaration.risk:
            continue
        risk_count += 1
        is_special_member = declaration.class_name is not None and declaration.name in {
            declaration.class_name,
            f"~{declaration.class_name}",
            "operator=",
        }
        is_deleted_contract = "= delete" in declaration.signature or "= default" in declaration.signature
        covered = declaration.direct_documented or (
            declaration.class_documented and (is_special_member or is_deleted_contract)
        )
        if covered:
            documented_count += 1
            continue
        failures.append(
            f"{declaration.path}:{declaration.line} high-risk prototype lacks contract comment: "
            f"{declaration.name} | {declaration.signature[:180]}"
        )
    return failures, len(declarations), risk_count, documented_count


def main(argv: list[str] | None = None) -> int:
    """运行头文件合同覆盖审计并输出有界摘要。"""
    parser = argparse.ArgumentParser(description="审计高风险头文件原型注释覆盖")
    parser.add_argument("--repo-root", type=Path, default=REPO_ROOT, help="repository root containing src/")
    args = parser.parse_args(argv)
    root = args.repo_root.resolve()
    failures, declaration_count, risk_count, documented_count = audit_headers(root)
    if failures:
        print("header contract audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    print(
        "header contract audit PASS:",
        f"declarations={declaration_count}",
        f"risk={risk_count}",
        f"risk_documented={documented_count}",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
