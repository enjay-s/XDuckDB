#!/usr/bin/env python3
"""注释 token 审计工具的聚焦词法合同测试。"""

from __future__ import annotations

import tempfile
import sys
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

from comment_token_audit import compare_paths, strip_comments_and_tokenize


class CommentTokenAuditTest(unittest.TestCase):
    """固定注释剥离器对字符串、原始字符串和块注释边界的行为。"""
    def test_comments_are_removed_but_string_contents_are_preserved(self) -> None:
        """验证普通注释被移除时，字符串中的注释样式文本仍完整保留。"""
        source = 'int x = 1; // comment\nconst char* s = "// not comment";'
        result = strip_comments_and_tokenize(source)

        self.assertIn('"// not comment"', result.tokens)
        self.assertNotIn("comment", result.tokens)

    def test_raw_and_prefixed_strings_keep_comment_like_text(self) -> None:
        """验证原始字符串和编码前缀字符串不会被误删其中的注释符号。"""
        cases = {
            'R"(// x /* y */)"': ('R"(// x /* y */)"',),
            'LR"(// x)"': ('LR"(// x)"',),
            'u8R"(// x)"': ('u8R"(// x)"',),
            'uR"(// x)"': ('uR"(// x)"',),
            'UR"(// x)"': ('UR"(// x)"',),
            'L"// x"': ('L"// x"',),
            'U"// x"': ('U"// x"',),
        }
        for source, expected in cases.items():
            with self.subTest(source=source):
                self.assertEqual(strip_comments_and_tokenize(source).tokens, expected)

    def test_block_comment_removal_keeps_adjacent_tokens(self) -> None:
        """验证块注释移除后相邻 token 的顺序和边界保持不变。"""
        result = strip_comments_and_tokenize("a/* removed */+b")
        self.assertEqual(result.tokens, ("a", "+", "b"))

    def test_directory_compare_reports_token_difference(self) -> None:
        """验证目录比较能定位首个非注释 token 差异并以失败状态结束。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            before = root / "before"
            after = root / "after"
            before.mkdir()
            after.mkdir()
            (before / "sample.cpp").write_text("int value = 1;", encoding="utf-8")
            (after / "sample.cpp").write_text("int value = 2;", encoding="utf-8")

            self.assertEqual(compare_paths(before, after), 1)


if __name__ == "__main__":
    unittest.main()
