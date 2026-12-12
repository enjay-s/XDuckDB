#!/usr/bin/env python3
"""Focused tests for the high-risk contract comment auditor."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import contract_comment_audit as audit


class ContractCommentAuditTest(unittest.TestCase):
    """固定合同关键词审计的通过、失败和目录唯一性规则。"""
    def test_requirement_passes_when_comment_has_keywords(self) -> None:
        """验证注释包含全部合同关键词时审计通过。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "protocol.hpp"
            source.write_text(
                "// 解码后复制字符串，非法 JSON 抛 invalid_argument，不发起网络。\n"
                "void decode_value();\n",
                encoding="utf-8",
            )
            requirement = audit.ContractRequirement(
                "protocol.hpp", "decode_value", ("复制", "invalid_argument", "不发起网络")
            )
            try:
                self.assertEqual(audit.audit_requirement(requirement, root), [])
            except Exception:
                raise

    def test_requirement_fails_when_keyword_missing(self) -> None:
        """验证缺少关键词时失败信息包含合同要求和源码位置。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "protocol.hpp"
            source.write_text("// Decode value.\nvoid decode_value();\n", encoding="utf-8")
            requirement = audit.ContractRequirement("protocol.hpp", "decode_value", ("复制",))
            try:
                failures = audit.audit_requirement(requirement, root)
                self.assertEqual(len(failures), 1)
                self.assertIn("missing contract keywords", failures[0])
            except Exception:
                raise

    def test_current_requirement_catalog_is_nonempty_and_unique(self) -> None:
        """验证当前合同目录非空且同一文件和符号不会重复登记。"""
        keys = [(item.path, item.symbol) for item in audit.REQUIREMENTS]
        self.assertGreaterEqual(len(keys), 30)
        self.assertEqual(len(keys), len(set(keys)))


if __name__ == "__main__":
    unittest.main()
