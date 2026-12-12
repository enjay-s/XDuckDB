#!/usr/bin/env python3
"""最终镜像 Grype 阻断门禁的聚焦测试。"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

from final_image_grype_gate import summarize_blockers


def write_report(path: Path, matches: list[dict[str, object]]) -> None:
    """生成可控的 Grype JSON 报告，用于测试漏洞分级门禁。"""
    path.write_text(json.dumps({"matches": matches}), encoding="utf-8")


def match(severity: str, vuln_id: str = "CVE-TEST", package: str = "pkg") -> dict[str, object]:
    """构造指定严重级别和包信息的 Grype match 对象。"""
    return {
        "vulnerability": {
            "id": vuln_id,
            "severity": severity,
            "fix": {"versions": ["1.2.3"]},
        },
        "artifact": {
            "name": package,
            "version": "1.0.0",
        },
    }


class FinalImageGrypeGateTest(unittest.TestCase):
    """固定 Grype Critical/High 阻断、Medium/Low 放行和畸形报告处理。"""
    def test_allows_medium_low_findings(self) -> None:
        """验证只有 Medium 和 Low 发现时门禁通过。"""
        with tempfile.TemporaryDirectory() as temporary:
            report = Path(temporary) / "grype.json"
            write_report(report, [match("Medium", "CVE-MEDIUM"), match("Low", "CVE-LOW")])

            severities, blockers = summarize_blockers(report)

        self.assertEqual(severities["Medium"], 1)
        self.assertEqual(severities["Low"], 1)
        self.assertEqual(blockers, [])

    def test_reports_critical_and_high_blockers(self) -> None:
        """验证 Critical 和 High 发现会被汇总为阻断错误。"""
        with tempfile.TemporaryDirectory() as temporary:
            report = Path(temporary) / "grype.json"
            write_report(report, [match("Critical", "CVE-CRIT"), match("High", "CVE-HIGH")])

            severities, blockers = summarize_blockers(report)

        self.assertEqual(severities["Critical"], 1)
        self.assertEqual(severities["High"], 1)
        self.assertEqual(len(blockers), 2)
        self.assertIn("CVE-CRIT", blockers[0])
        self.assertIn("CVE-HIGH", blockers[1])

    def test_cli_fails_on_high(self) -> None:
        """验证 CLI 遇到 High 漏洞时返回非零退出码。"""
        with tempfile.TemporaryDirectory() as temporary:
            report = Path(temporary) / "grype.json"
            write_report(report, [match("High", "CVE-HIGH", "libc6")])
            result = subprocess.run(
                [sys.executable, str(TESTS_DIR / "final_image_grype_gate.py"), str(report)],
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
            )

        self.assertEqual(result.returncode, 1)
        self.assertIn("Critical/High vulnerability gate FAILED", result.stderr)
        self.assertIn("CVE-HIGH", result.stderr)

    def test_cli_passes_without_high_or_critical(self) -> None:
        """验证没有 High/Critical 时 CLI 成功退出。"""
        with tempfile.TemporaryDirectory() as temporary:
            report = Path(temporary) / "grype.json"
            write_report(report, [match("Medium", "CVE-MEDIUM"), match("Low", "CVE-LOW")])
            result = subprocess.run(
                [sys.executable, str(TESTS_DIR / "final_image_grype_gate.py"), str(report)],
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
            )

        self.assertEqual(result.returncode, 0)
        self.assertIn("Critical/High vulnerability gate PASS", result.stdout)

    def test_rejects_malformed_match_without_silent_skip(self) -> None:
        """验证缺少匹配字段的报告触发错误，而不是被静默忽略。"""
        with tempfile.TemporaryDirectory() as temporary:
            report = Path(temporary) / "grype.json"
            write_report(report, [{"vulnerability": {"id": "CVE-BAD"}}])
            result = subprocess.run(
                [sys.executable, str(TESTS_DIR / "final_image_grype_gate.py"), str(report)],
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
            )

        self.assertEqual(result.returncode, 2)
        self.assertIn("missing an artifact object", result.stderr)

    def test_rejects_non_object_match_entry(self) -> None:
        """验证非对象 match 条目会导致门禁失败。"""
        for malformed_match in (None, "CVE-TEST", 7):
            with self.subTest(malformed_match=malformed_match):
                with tempfile.TemporaryDirectory() as temporary:
                    report = Path(temporary) / "grype.json"
                    write_report(report, [malformed_match])  # type: ignore[list-item]
                    result = subprocess.run(
                        [sys.executable, str(TESTS_DIR / "final_image_grype_gate.py"), str(report)],
                        text=True,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                        check=False,
                    )

                self.assertEqual(result.returncode, 2)
                self.assertIn("Grype match entry must be a JSON object", result.stderr)


if __name__ == "__main__":
    unittest.main()
