#!/usr/bin/env python3
"""文档身份新鲜度审计的聚焦测试。"""

from __future__ import annotations
import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import doc_freshness_audit as audit


class DocFreshnessAuditTest(unittest.TestCase):
    def test_stale_current_sha_is_reported(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "docs").mkdir()
            (root / "docs" / "matrix.md").write_text(
                "# Matrix\n\n当前远端 HEAD 是 `5fea76e8d37a4fb4e38968c82908790043399671`。\n",
                encoding="utf-8",
            )
            failures = audit.audit_current_identity_wording(root)
            self.assertEqual(len(failures), 1)
            self.assertIn("matrix.md:3", failures[0])

    def test_historical_baseline_is_allowed(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "docs").mkdir()
            (root / "docs" / "matrix.md").write_text(
                "# Matrix\n\n历史闭合基线 `5fea76e...` 的 Run87 只绑定该 SHA。\n",
                encoding="utf-8",
            )
            self.assertEqual(audit.audit_current_identity_wording(root), [])

    def test_canonical_owner_is_exempt(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "docs").mkdir()
            (root / "docs" / "release-readiness.md").write_text(
                "# Release\n\n当前远端 HEAD 是 `796dbda...`。\n",
                encoding="utf-8",
            )
            self.assertEqual(audit.audit_current_identity_wording(root), [])

    def test_historical_timeline_owner_is_exempt(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "docs").mkdir()
            (root / "docs" / "compatibility.md").write_text(
                "# Compatibility\n\n## 当前权威状态（R363）\n\n当前远端代码身份是 `5fea76e...`。\n",
                encoding="utf-8",
            )
            self.assertEqual(audit.audit_current_identity_wording(root), [])

    def test_current_repository_has_no_stale_noncanonical_identity(self) -> None:
        self.assertEqual(audit.audit_current_identity_wording(), [])


if __name__ == "__main__":
    unittest.main()
