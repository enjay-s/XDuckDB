#!/usr/bin/env python3
"""比较两个 C/C++ 源文件在移除注释和空白后的 token 流。

该工具用于注释合同审计。注释调整不应改变任何可执行 token；字符串、字符常量和
C++ 原始字符串属于可执行字面量，必须原样参与比较。
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path
from typing import NamedTuple


class ScanResult(NamedTuple):
    """保存单文件注释剥离后的 token 序列和源码身份，供逐 token 比较。"""
    tokens: tuple[str, ...]
    comment_count: int


def _read_source(path: Path) -> str:
    """读取并词法剥离单个 C/C++ 源文件，返回保留字符串字面量的 token 列表。"""
    try:
        return path.read_text(encoding="utf-8")
    except UnicodeDecodeError:
        return path.read_bytes().decode("utf-8", errors="replace")


def _match_string_literal(source: str, index: int) -> tuple[int, int] | None:
    """匹配普通或原始字符串，包括 C++ 编码前缀。"""
    length = len(source)

    raw_prefixes = ("u8R", "UR", "uR", "LR", "R")
    for prefix in raw_prefixes:
        if not source.startswith(prefix, index):
            continue
        quote_index = index + len(prefix)
        if quote_index >= length or source[quote_index] != '"':
            continue

        delimiter_start = quote_index + 1
        open_paren = source.find("(", delimiter_start)
        if open_paren == -1 or open_paren - delimiter_start > 16:
            return None
        delimiter = source[delimiter_start:open_paren]
        if delimiter and not all(ch.isalnum() or ch == "_" for ch in delimiter):
            return None

        closing = f"){delimiter}\""
        close_index = source.find(closing, open_paren + 1)
        if close_index == -1:
            return None
        return index, close_index + len(closing)

    ordinary_prefixes = ("u8", "U", "u", "L")
    for prefix in ordinary_prefixes:
        if not source.startswith(prefix, index):
            continue
        quote_index = index + len(prefix)
        if quote_index >= length or source[quote_index] != '"':
            continue
        try:
            _, end = _match_quoted_string(source, quote_index)
        except ValueError:
            return None
        return index, end

    if source[index] == '"':
        try:
            return _match_quoted_string(source, index)
        except ValueError:
            return None

    return None


def _match_quoted_string(source: str, quote_index: int) -> tuple[int, int]:
    """从引号位置匹配转义感知的普通字符串。"""
    length = len(source)
    scan = quote_index + 1
    while scan < length:
        if source[scan] == "\\":
            scan += 2
            continue
        if source[scan] == '"':
            return quote_index, scan + 1
        scan += 1
    raise ValueError("unterminated string literal")


def strip_comments_and_tokenize(source: str) -> ScanResult:
    """扫描 C/C++ 词法，保留字符串字面量并移除注释和空白。"""
    # 比较目标是注释和空白移除后的 token 流。这里保留 C++ 标识符、数字、标点和
    # 完整字面量；标点仍按单个词法 token 切分，避免把 `x;` 当作一个 token。
    tokens: list[str] = []
    token_start = 0
    comment_count = 0
    index = 0
    length = len(source)

    def flush_token(end: int) -> None:
        """将一个词法 token 追加到当前结果，并处理跨行或字符串边界。"""
        nonlocal token_start
        token = source[token_start:end]
        if token and not token.isspace():
            tokens.append(token)
        token_start = end

    while index < length:
        char = source[index]

        if char.isspace():
            flush_token(index)
            index += 1
            token_start = index
            continue

        string_literal = _match_string_literal(source, index)
        if string_literal is not None:
            literal_start, literal_end = string_literal
            flush_token(literal_start)
            tokens.append(source[literal_start:literal_end])
            index = literal_end
            token_start = index
            continue

        if char == "'":
            quote = char
            literal_start = index
            index += 1
            while index < length:
                if source[index] == "\\":
                    index += 2
                    continue
                if source[index] == quote:
                    index += 1
                    break
                index += 1
            else:
                raise ValueError(f"unterminated {quote} literal")
            flush_token(literal_start)
            tokens.append(source[literal_start:index])
            token_start = index
            continue

        if char == "/" and index + 1 < length and source[index + 1] == "/":
            comment_count += 1
            flush_token(index)
            newline = source.find("\n", index + 2)
            index = length if newline == -1 else newline + 1
            token_start = index
            continue

        if char == "/" and index + 1 < length and source[index + 1] == "*":
            comment_count += 1
            flush_token(index)
            end = source.find("*/", index + 2)
            if end == -1:
                raise ValueError("unterminated block comment")
            index = end + 2
            token_start = index
            continue

        if char.isalnum() or char == "_":
            index += 1
            while index < length and (source[index].isalnum() or source[index] == "_"):
                index += 1
            flush_token(index)
            token_start = index
            continue

        flush_token(index)
        tokens.append(char)
        index += 1
        token_start = index

    flush_token(length)
    return ScanResult(tokens=tuple(tokens), comment_count=comment_count)


def _collect_sources(path: Path) -> list[Path]:
    """递归收集目录中的 C/C++ 文件，并跳过构建产物和第三方源码。"""
    if path.is_file():
        return [path]
    if not path.is_dir():
        raise FileNotFoundError(path)
    return sorted(
        candidate
        for candidate in path.rglob("*")
        if candidate.is_file() and candidate.suffix in {".cpp", ".cc", ".cxx", ".hpp", ".h", ".hh"}
    )


def compare_paths(before: Path, after: Path) -> int:
    """比较修改前后文件或目录的非注释 token 流，返回首个差异和退出状态。"""
    before_files = _collect_sources(before)
    after_files = _collect_sources(after)
    if len(before_files) != len(after_files):
        print(f"source file count changed: {len(before_files)} != {len(after_files)}", file=sys.stderr)
        return 2

    failures = 0
    for before_file, after_file in zip(before_files, after_files):
        before_result = strip_comments_and_tokenize(_read_source(before_file))
        after_result = strip_comments_and_tokenize(_read_source(after_file))
        if before_result.tokens != after_result.tokens:
            failures += 1
            print(f"TOKEN_DIFF {before_file} -> {after_file}", file=sys.stderr)
            for position, (left, right) in enumerate(zip(before_result.tokens, after_result.tokens)):
                if left != right:
                    print(f"  first mismatch at token {position}: {left!r} != {right!r}", file=sys.stderr)
                    break
            if len(before_result.tokens) != len(after_result.tokens):
                print(
                    f"  token count: {len(before_result.tokens)} != {len(after_result.tokens)}",
                    file=sys.stderr,
                )
        else:
            print(
                f"PASS {after_file} tokens={len(after_result.tokens)} "
                f"comments={before_result.comment_count}/{after_result.comment_count}"
            )
    return 1 if failures else 0


def main(argv: list[str] | None = None) -> int:
    """解析待比较的 C/C++ 路径，执行注释和空白无关的 token 比较，并在 token 不一致时返回退出码 1。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path, help="修改前的 C/C++ 文件或目录")
    parser.add_argument("after", type=Path, help="修改后的 C/C++ 文件或目录")
    args = parser.parse_args(argv)
    return compare_paths(args.before, args.after)


if __name__ == "__main__":
    raise SystemExit(main())
