#!/usr/bin/env python3
"""验证 SPDX 许可证正文增强的确定性、来源绑定和失败边界。"""

from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import tempfile
import unittest
from pathlib import Path

from tests.final_image_license_gate_test import document


TESTS_DIR = Path(__file__).resolve().parent
COMMIT = "a" * 40
COPYRIGHT_PATH = "usr/share/doc/fixture/copyright"
COMMON_PATH = "usr/share/common-licenses/Fixture-2.0"


def sha256_text(text: str) -> str:
    """返回 UTF-8 正文的 SHA256，供测试构造自洽来源包。"""
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def bundle(copyright_text: str, common_text: str = "") -> dict:
    """构造最小来源包；正文只用于单元测试，不代表真实许可证。"""
    files = {COPYRIGHT_PATH: {"text": copyright_text, "sha256": sha256_text(copyright_text)}}
    if common_text:
        files[COMMON_PATH] = {"text": common_text, "sha256": sha256_text(common_text)}
    return {
        "schema": "xduckdb.final-image-license-sources/v1",
        "status": "SOURCES_COLLECTED_NOT_LICENSE_CLEARED",
        "worker_source_commit": COMMIT,
        "image_id": "sha256:" + "b" * 64,
        "packages": [{
            "spdx_id": "SPDXRef-package",
            "name": "fixture",
            "version": "1.0",
            "architecture": "amd64",
            "copyright_path": COPYRIGHT_PATH,
        }],
        "files": files,
    }


def spdx() -> dict:
    """构造增强器需要的 SPDX 身份和命名 LicenseRef。"""
    value = document()
    value["packages"][0]["versionInfo"] = COMMIT
    package = value["packages"][1]
    package["SPDXID"] = "SPDXRef-package"
    package["licenseDeclared"] = "LicenseRef-fixture"
    package["licenseConcluded"] = "NOASSERTION"
    value["hasExtractedLicensingInfos"] = [{
        "licenseId": "LicenseRef-fixture",
        "name": "Fixture",
        "extractedText": "NOASSERTION",
    }]
    return value


class FinalImageLicenseEnrichTest(unittest.TestCase):
    """覆盖正文提取、引用重写、稳定 ID 和 fail-closed 合同。"""

    @classmethod
    def setUpClass(cls) -> None:
        """加载当前候选实现，避免导入系统同名模块。"""
        spec = importlib.util.spec_from_file_location(
            "final_image_license_enrich", TESTS_DIR / "final_image_license_enrich.py"
        )
        cls.enrich = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.enrich)

    def test_direct_dep5_section_is_bound_to_copyright_bytes(self) -> None:
        copyright_text = (
            "Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\n"
            "License: Fixture\n"
            " Synthetic fixture license text.\n"
        )
        enriched, mapping = self.enrich.enrich(spdx(), bundle(copyright_text))
        gate = self.enrich.gate.audit_document(enriched)
        self.assertEqual(gate["gate"], "PASS_LIMITED_SCOPE")
        record = enriched["hasExtractedLicensingInfos"][-1]
        self.assertIn("Synthetic fixture license text.", record["extractedText"])
        source = mapping["mappings"][record["licenseId"]]["sources"][0]
        self.assertEqual(source["source_path"], COPYRIGHT_PATH)
        self.assertEqual(source["source_sha256"], sha256_text(copyright_text))
        self.assertEqual(source["binding"], "dep5-license-section")
        self.assertEqual(enriched["packages"][1]["licenseDeclared"], record["licenseId"])

    def test_explicit_common_license_comment_is_used(self) -> None:
        common_text = "Synthetic common license full text.\n"
        copyright_text = (
            "License: Fixture\n"
            "Comment: see /usr/share/common-licenses/Fixture-2.0 for details.\n"
        )
        enriched, mapping = self.enrich.enrich(
            spdx(), bundle(copyright_text, common_text)
        )
        record = enriched["hasExtractedLicensingInfos"][-1]
        self.assertIn("Synthetic common license full text.", record["extractedText"])
        source = mapping["mappings"][record["licenseId"]]["sources"][0]
        self.assertEqual(source["source_path"], COMMON_PATH)
        self.assertEqual(source["binding"], "deb-common-license")

    def test_hash_ref_uses_copyright_matching_hash(self) -> None:
        copyright_text = "Hash-bound copyright body.\n"
        digest = hashlib.sha256(copyright_text.encode()).hexdigest()
        value = spdx()
        value["packages"][1]["licenseDeclared"] = f"LicenseRef-{digest}"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": f"LicenseRef-{digest}",
            "name": f"sha256:{digest}",
            "extractedText": "NOASSERTION",
        }]
        enriched, mapping = self.enrich.enrich(value, bundle(copyright_text))
        record = next(item for item in enriched["hasExtractedLicensingInfos"]
                      if item["licenseId"] == f"LicenseRef-{digest}")
        self.assertEqual(record["extractedText"], copyright_text)
        self.assertEqual(mapping["mappings"][f"LicenseRef-{digest}"]["binding"],
                         "syft-content-hash")

    def test_missing_source_fails_closed(self) -> None:
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(spdx(), bundle("License: Other\n Other text.\n"))

    def test_wider_syft_name_uses_same_family_dep5_section(self) -> None:
        copyright_text = (
            "License: GFDL-1.3+-no-invariant\n"
            " GFDL 1.3 section text.\n"
        )
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GFDL-3"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GFDL-3",
            "name": "GFDL-3",
            "extractedText": "NOASSERTION",
        }]

        enriched, mapping = self.enrich.enrich(value, bundle(copyright_text))
        record = enriched["hasExtractedLicensingInfos"][-1]
        source = mapping["mappings"][record["licenseId"]]["sources"][0]
        self.assertEqual(source["binding"], "dep5-family-aggregate")
        self.assertEqual(source["source_path"], COPYRIGHT_PATH)
        self.assertIn("GFDL 1.3 section text.", record["extractedText"])

    def test_known_family_without_section_uses_copyright_fallback(self) -> None:
        copyright_text = "License: Other\n GPL-family package copyright context.\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GPL-9"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GPL-9",
            "name": "GPL-9",
            "extractedText": "NOASSERTION",
        }]

        enriched, mapping = self.enrich.enrich(value, bundle(copyright_text))
        record = enriched["hasExtractedLicensingInfos"][-1]
        source = mapping["mappings"][record["licenseId"]]["sources"][0]
        self.assertEqual(source["binding"], "package-copyright-fulltext-fallback")
        self.assertEqual(source["source_path"], COPYRIGHT_PATH)
        self.assertIn("GPL-family package copyright context.", record["extractedText"])

    def test_identity_mismatch_fails_closed(self) -> None:
        source_bundle = bundle("License: Fixture\n Text.\n")
        source_bundle["worker_source_commit"] = "b" * 40
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(spdx(), source_bundle)

    def test_output_ids_are_stable_and_original_bytes_are_not_rewritten(self) -> None:
        copyright_text = "License: Fixture\n Stable text.\n"
        original = json.dumps(spdx(), sort_keys=True).encode("utf-8")
        first, first_mapping = self.enrich.enrich(spdx(), bundle(copyright_text))
        second, second_mapping = self.enrich.enrich(spdx(), bundle(copyright_text))
        self.assertEqual(json.dumps(first, sort_keys=True), json.dumps(second, sort_keys=True))
        self.assertEqual(first_mapping, second_mapping)
        self.assertEqual(json.dumps(spdx(), sort_keys=True).encode("utf-8"), original)

    def test_cli_writes_enriched_spdx_and_mapping_without_overwrite(self) -> None:
        copyright_text = "License: Fixture\n CLI text.\n"
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            spdx_path = directory / "spdx.json"
            sources_path = directory / "sources.json"
            output_spdx = directory / "enriched.json"
            output_mapping = directory / "mapping.json"
            spdx_path.write_text(json.dumps(spdx()))
            sources_path.write_text(json.dumps(bundle(copyright_text)))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                code = self.enrich.main([
                    "--spdx", str(spdx_path), "--sources", str(sources_path),
                    "--output-spdx", str(output_spdx), "--output-mapping", str(output_mapping),
                ])
            self.assertEqual(code, 0, output.getvalue())
            enriched = json.loads(output_spdx.read_text())
            self.assertEqual(self.enrich.gate.audit_document(enriched)["gate"],
                             "PASS_LIMITED_SCOPE")
            second_code = self.enrich.main([
                    "--spdx", str(spdx_path), "--sources", str(sources_path),
                    "--output-spdx", str(output_spdx), "--output-mapping", str(output_mapping),
                ])
            self.assertEqual(second_code, 2)


if __name__ == "__main__":
    unittest.main()
