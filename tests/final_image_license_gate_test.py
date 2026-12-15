#!/usr/bin/env python3
"""验证最终镜像许可证正文门禁拒绝缺失、占位、悬空引用及畸形输入。"""

from __future__ import annotations

import contextlib
import copy
import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parent


def document() -> dict:
    """构造最小 SPDX 合同样本；样本文本不作为任何真实依赖的许可证证据。"""
    return {
        "spdxVersion": "SPDX-2.3",
        "SPDXID": "SPDXRef-DOCUMENT",
        "packages": [
            {
                "SPDXID": "SPDXRef-image",
                "name": "fixture-image",
                "primaryPackagePurpose": "CONTAINER",
                "licenseDeclared": "NOASSERTION",
                "licenseConcluded": "NOASSERTION",
            },
            {
                "SPDXID": "SPDXRef-package",
                "name": "fixture-package",
                "licenseDeclared": "MIT AND LicenseRef-fixture",
                "licenseConcluded": "NOASSERTION",
            },
        ],
        "relationships": [
            {
                "spdxElementId": "SPDXRef-DOCUMENT",
                "relationshipType": "DESCRIBES",
                "relatedSpdxElement": "SPDXRef-image",
            }
        ],
        "hasExtractedLicensingInfos": [
            {
                "licenseId": "LicenseRef-fixture",
                "extractedText": "Synthetic unit-test license content; not a real package license.",
            }
        ],
    }


class FinalImageLicenseWorkflowTest(unittest.TestCase):
    """确保正文保留与内容门禁在真实 workflow 中生效，而不只是存在测试文件。"""

    def test_workflow_preserves_content_and_runs_blocking_gate(self) -> None:
        """固定工具版本、正文开关、独立门禁和产物归档均须存在。"""
        text = (REPO_ROOT / ".github/workflows/build.yml").read_text()
        job = text.split("\n  final-image-supply-chain:", 1)[1].split("\n  java-reference:", 1)[0]
        self.assertIn('syft-version: v1.54.0', job)
        self.assertIn('SYFT_LICENSE_CONTENT: all', job)
        self.assertIn('python3 tests/final_image_license_enrich.py', job)
        self.assertIn('final-image.license-enriched.spdx.json', job)
        self.assertIn('python3 tests/runtime_package_owner_bind.py', job)
        self.assertIn('final-image.enriched.spdx.json', job)
        self.assertIn('python3 tests/final_image_license_gate.py \\\n            test/localrun/ci-final-image-supply-chain/final-image.enriched.spdx.json', job)
        self.assertIn('license-content-gate.json', job)
        self.assertIn('license-enrichment.json', job)
        self.assertNotIn('continue-on-error:', job)


class FinalImageLicenseGateTest(unittest.TestCase):
    """使用隔离输入验证内容门禁和 CLI 的拒绝边界，不读取真实生产数据。"""

    @classmethod
    def setUpClass(cls) -> None:
        """从产品测试目录加载候选门禁，避免同名系统模块污染测试。"""
        spec = importlib.util.spec_from_file_location(
            "final_image_license_gate", TESTS_DIR / "final_image_license_gate.py"
        )
        cls.gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.gate)

    def test_accepts_resolved_custom_text_and_keeps_limited_scope(self) -> None:
        summary = self.gate.audit_document(document())
        self.assertEqual(summary["gate"], "PASS_LIMITED_SCOPE")
        self.assertEqual(summary["packages_checked"], 1)
        self.assertEqual(summary["container_roots"], 1)
        self.assertEqual(summary["custom_licenses"], 1)
        self.assertEqual(summary["legal_acceptance"], "NOT_ASSESSED")

    def test_rejects_placeholder_text_including_unused_records(self) -> None:
        for text in ("", " ", "NOASSERTION", "NONE", " noassertion\n", "\x00"):
            for unused in (False, True):
                with self.subTest(text=text, unused=unused):
                    value = document()
                    record = value["hasExtractedLicensingInfos"][0]
                    if unused:
                        record = {"licenseId": "LicenseRef-unused"}
                        value["hasExtractedLicensingInfos"].append(record)
                    record["extractedText"] = text
                    summary = self.gate.audit_document(value)
                    self.assertEqual(summary["gate"], "FAIL")
                    self.assertGreater(summary["findings"]["missing_license_text"], 0)

    def test_rejects_dangling_reference_and_missing_package_assertion(self) -> None:
        value = document()
        value["hasExtractedLicensingInfos"] = []
        self.assertEqual(self.gate.audit_document(value)["findings"]["unresolved_license_ref"], 1)
        value = document()
        value["packages"][1]["licenseDeclared"] = "NOASSERTION"
        self.assertEqual(self.gate.audit_document(value)["findings"]["package_without_license"], 1)

    def test_concluded_ref_requires_text_just_like_declared(self) -> None:
        value = document()
        value["packages"][1]["licenseDeclared"] = "NOASSERTION"
        value["packages"][1]["licenseConcluded"] = "LicenseRef-fixture"
        self.assertEqual(self.gate.audit_document(value)["gate"], "PASS_LIMITED_SCOPE")
        value["hasExtractedLicensingInfos"][0]["extractedText"] = "NOASSERTION"
        self.assertEqual(self.gate.audit_document(value)["gate"], "FAIL")

    def test_only_described_container_root_may_lack_license(self) -> None:
        value = document()
        value["packages"][1]["primaryPackagePurpose"] = "CONTAINER"
        value["packages"][1]["licenseDeclared"] = "NOASSERTION"
        self.assertEqual(self.gate.audit_document(value)["findings"]["package_without_license"], 1)
        value["relationships"] = []
        with self.assertRaises(self.gate.GateError):
            self.gate.audit_document(value)

    def test_file_level_and_license_info_arrays_cannot_hide_missing_refs(self) -> None:
        for field in ("licenseInfoFromFiles", "licenseConcluded"):
            value = document()
            value["packages"][1][field] = (
                ["LicenseRef-missing"] if field == "licenseInfoFromFiles" else "LicenseRef-missing"
            )
            self.assertEqual(self.gate.audit_document(value)["gate"], "FAIL")
        value = document()
        value["files"] = [{"SPDXID": "SPDXRef-file", "licenseConcluded": "NOASSERTION",
                           "licenseInfoInFiles": ["LicenseRef-missing"]}]
        self.assertEqual(self.gate.audit_document(value)["gate"], "FAIL")

    def test_rejects_duplicate_identifiers_and_invalid_shapes(self) -> None:
        bad_inputs = [None, [], {}, {"spdxVersion": "SPDX-3.0"}]
        for key, replacement in (("packages", []), ("packages", [None]),
                                 ("hasExtractedLicensingInfos", [None]),
                                 ("relationships", [None]), ("files", "not-an-array")):
            value = document()
            value[key] = replacement
            bad_inputs.append(value)
        for key in ("packages", "hasExtractedLicensingInfos"):
            value = document()
            value[key].append(copy.deepcopy(value[key][-1]))
            bad_inputs.append(value)
        value = document()
        value["packages"][1]["licenseDeclared"] = None
        bad_inputs.append(value)
        value = document()
        value["packages"] = value["packages"][:1]
        bad_inputs.append(value)
        for value in bad_inputs:
            with self.subTest(value=value), self.assertRaises(self.gate.GateError):
                self.gate.audit_document(value)

    def test_rejects_malformed_and_external_license_expressions(self) -> None:
        for expression in ("LicenseRef-", "MIT AND", "(MIT", "MIT OR OR Apache-2.0",
                           "MIT LicenseRef-fixture", "DocumentRef-other:LicenseRef-x",
                           "NOASSERTION AND MIT", "MIT WITH", "MIT AND ( )"):
            with self.subTest(expression=expression):
                value = document()
                value["packages"][1]["licenseDeclared"] = expression
                with self.assertRaises(self.gate.GateError):
                    self.gate.audit_document(value)

    def test_accepts_compound_expression_and_standard_only_document(self) -> None:
        value = document()
        value["packages"][1]["licenseDeclared"] = (
            "(MIT OR Apache-2.0) AND (GPL-2.0-only WITH Classpath-exception-2.0)"
        )
        value["hasExtractedLicensingInfos"] = []
        self.assertEqual(self.gate.audit_document(value)["gate"], "PASS_LIMITED_SCOPE")

    def test_enforces_count_and_expression_limits(self) -> None:
        value = document()
        with mock.patch.object(self.gate, "MAX_PACKAGES", 1):
            with self.assertRaises(self.gate.GateError):
                self.gate.audit_document(value)
        value["packages"][1]["licenseDeclared"] = "x" * (self.gate.MAX_EXPRESSION_BYTES + 1)
        with self.assertRaises(self.gate.GateError):
            self.gate.audit_document(value)

    def test_cli_exit_codes_and_no_raw_input_leak(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "input.json"
            for contents, expected in (
                (json.dumps(document()), 0),
                (json.dumps(document()).replace("Synthetic unit-test license content; not a real package license.",
                                                "NOASSERTION"), 1),
                ('{"private-input-do-not-print": invalid}', 2),
                ('{"packages":[],"packages":[]}', 2),
                ('{"value": NaN}', 2),
            ):
                path.write_text(contents)
                process = subprocess.run(
                    [sys.executable, str(TESTS_DIR / "final_image_license_gate.py"), str(path)],
                    capture_output=True, text=True, timeout=10, check=False,
                )
                self.assertEqual(process.returncode, expected, process.stdout + process.stderr)
                self.assertNotIn("private-input-do-not-print", process.stdout + process.stderr)
                self.assertNotIn(str(path), process.stdout + process.stderr)
                summary = json.loads(process.stdout)
                self.assertIn(summary["gate"], ("PASS_LIMITED_SCOPE", "FAIL", "ERROR"))

    def test_bounded_reader_rejects_oversize_before_json_parsing(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "input.json"
            path.write_text(json.dumps(document()))
            with mock.patch.object(self.gate, "MAX_REPORT_BYTES", 8):
                output = io.StringIO()
                with contextlib.redirect_stdout(output):
                    self.assertEqual(self.gate.main([str(path)]), 2)
                self.assertEqual(json.loads(output.getvalue())["error"], "report_too_large")


if __name__ == "__main__":
    unittest.main()
