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


def spdx_bytes(value: dict) -> bytes:
    """返回与增强器规范化合同一致的 SPDX 字节。"""
    return (json.dumps(value, sort_keys=True, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


def bundle(spdx_value: dict, copyright_text: str, common_text: str = "") -> dict:
    """构造最小来源包；正文只用于单元测试，不代表真实许可证。"""
    copyright_digest = sha256_text(copyright_text)
    files = {COPYRIGHT_PATH: {"text": copyright_text, "sha256": copyright_digest}}
    if common_text:
        files[COMMON_PATH] = {"text": common_text, "sha256": sha256_text(common_text)}
    spdx_value["files"] = [
        {
            "SPDXID": "SPDXRef-file-copyright",
            "fileName": "/" + COPYRIGHT_PATH,
            "checksums": [{"algorithm": "SHA256", "checksumValue": copyright_digest}],
        }
    ]
    if common_text:
        spdx_value["files"].append({
            "SPDXID": "SPDXRef-file-common",
            "fileName": "/" + COMMON_PATH,
            "checksums": [{
                "algorithm": "SHA256",
                "checksumValue": sha256_text(common_text),
            }],
        })
    package = spdx_value["packages"][1]
    package["externalRefs"] = [{
        "referenceCategory": "PACKAGE-MANAGER",
        "referenceType": "purl",
        "referenceLocator": "pkg:deb/ubuntu/fixture@1.0?arch=amd64",
    }]
    package["sourceInfo"] = (
        "acquired package info from DPKG DB: /var/lib/dpkg/status, /" + COPYRIGHT_PATH
    )
    return {
        "schema": "xduckdb.final-image-license-sources/v1",
        "status": "SOURCES_COLLECTED_NOT_LICENSE_CLEARED",
        "worker_source_commit": COMMIT,
        "image_id": "sha256:" + "b" * 64,
        "input_sha256": {"spdx": hashlib.sha256(spdx_bytes(spdx_value)).hexdigest()},
        "packages": [{
            "spdx_id": "SPDXRef-package",
            "name": "fixture",
            "version": "1.0",
            "architecture": "amd64",
            "purl": "pkg:deb/ubuntu/fixture@1.0?arch=amd64",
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
    package["name"] = "fixture"
    package["versionInfo"] = "1.0"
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
        value = spdx()
        value = spdx()
        enriched, mapping = self.enrich.enrich(value, bundle(value, copyright_text))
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
        value = spdx()
        enriched, mapping = self.enrich.enrich(
            value, bundle(value, copyright_text, common_text)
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
        enriched, mapping = self.enrich.enrich(value, bundle(value, copyright_text))
        record = next(item for item in enriched["hasExtractedLicensingInfos"]
                      if item["licenseId"] == f"LicenseRef-{digest}")
        self.assertEqual(record["extractedText"], copyright_text)
        self.assertEqual(mapping["mappings"][f"LicenseRef-{digest}"]["binding"],
                         "syft-content-hash")

    def test_missing_source_fails_closed(self) -> None:
        with self.assertRaises(self.enrich.gate.GateError):
            value = spdx()
            self.enrich.enrich(value, bundle(value, "License: Other\n Other text.\n"))

    def test_distinct_version_label_does_not_use_family_fallback(self) -> None:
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

        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, bundle(value, copyright_text))

    def test_exact_gfdl_short_name_uses_explicit_fixed_file(self) -> None:
        common_text = "Synthetic GFDL 1.3 common text.\n"
        copyright_text = "License: GFDL-3\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GFDL-3"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GFDL-3",
            "name": "GFDL-3",
            "extractedText": "NOASSERTION",
        }]
        bundle_value = bundle(value, copyright_text, common_text)
        bundle_value["files"]["usr/share/common-licenses/GFDL-1.3"] = bundle_value["files"].pop(COMMON_PATH)
        bundle_value["files"]["usr/share/common-licenses/GFDL-1.3"]["sha256"] = sha256_text(common_text)
        value["files"][1]["fileName"] = "usr/share/common-licenses/GFDL-1.3"
        value["files"][1]["checksums"][0]["checksumValue"] = sha256_text(common_text)
        bundle_value["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()
        enriched, mapping = self.enrich.enrich(value, bundle_value)
        record = enriched["hasExtractedLicensingInfos"][-1]
        self.assertIn("Synthetic GFDL 1.3 common text.", record["extractedText"])
        source = mapping["mappings"][record["licenseId"]]["sources"][0]
        self.assertEqual(source["source_path"], "usr/share/common-licenses/GFDL-1.3")

    def test_zero_sha1_version_alias_is_validated_against_target_digest(self) -> None:
        """Syft 占位别名记录没有 SHA256 时，增强器必须使用版本化目标摘要。"""
        alias_path = "usr/share/common-licenses/GPL"
        target_path = "usr/share/common-licenses/GPL-3"
        common_text = "Synthetic GPL versioned license body.\n"
        copyright_text = "License: GPL-3\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GPL-3"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GPL-3",
            "name": "GPL-3",
            "extractedText": "NOASSERTION",
        }]
        bundle_value = bundle(value, copyright_text, common_text)
        target_record = bundle_value["files"].pop(COMMON_PATH)
        bundle_value["files"][target_path] = target_record
        bundle_value["files"][alias_path] = dict(target_record)
        value["files"][1]["fileName"] = "/" + target_path
        value["files"][1]["checksums"][0]["checksumValue"] = sha256_text(common_text)
        value["files"].append({
            "SPDXID": "SPDXRef-file-gpl-alias",
            "fileName": "/" + alias_path,
            "checksums": [{"algorithm": "SHA1", "checksumValue": "0" * 40}],
        })
        bundle_value["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()

        enriched, mapping = self.enrich.enrich(value, bundle_value)
        self.assertEqual(self.enrich.gate.audit_document(enriched)["gate"],
                         "PASS_LIMITED_SCOPE")
        self.assertIn(common_text.strip(),
                      enriched["hasExtractedLicensingInfos"][-1]["extractedText"])
        source_paths = {item["source_path"]
                        for item in mapping["mappings"][
                            enriched["packages"][1]["licenseDeclared"]
                        ]["sources"]}
        self.assertIn(target_path, source_paths)

    def test_duplicate_alias_records_are_rejected_by_standalone_enrich(self) -> None:
        """同一归一化别名存在两条记录时，增强入口不能用字典末值消除歧义。"""
        alias_path = "usr/share/common-licenses/GPL"
        target_path = "usr/share/common-licenses/GPL-3"
        common_text = "Synthetic GPL versioned license body.\n"
        copyright_text = "License: GPL-3\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GPL-3"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GPL-3",
            "name": "GPL-3",
            "extractedText": "NOASSERTION",
        }]
        bundle_value = bundle(value, copyright_text, common_text)
        target_record = bundle_value["files"].pop(COMMON_PATH)
        bundle_value["files"][target_path] = target_record
        bundle_value["files"][alias_path] = dict(target_record)
        value["files"][1]["fileName"] = "/" + target_path
        value["files"][1]["checksums"][0]["checksumValue"] = sha256_text(common_text)
        value["files"].append({
            "SPDXID": "SPDXRef-file-gpl-alias",
            "fileName": "/" + alias_path,
            "checksums": [{"algorithm": "SHA1", "checksumValue": "0" * 40}],
        })
        duplicate = {
            "SPDXID": "SPDXRef-file-gpl-alias-duplicate",
            "fileName": alias_path,
            "checksums": [{"algorithm": "SHA256", "checksumValue": sha256_text(common_text)}],
        }
        value["files"].append(duplicate)
        bundle_value["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()

        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, bundle_value)

    def test_nonplaceholder_alias_sha1_is_rejected_by_standalone_enrich(self) -> None:
        """非全零 SHA1 不属于符号链接占位合同，增强入口必须失败关闭。"""
        alias_path = "usr/share/common-licenses/GPL"
        target_path = "usr/share/common-licenses/GPL-3"
        common_text = "Synthetic GPL versioned license body.\n"
        copyright_text = "License: GPL-3\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GPL-3"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GPL-3",
            "name": "GPL-3",
            "extractedText": "NOASSERTION",
        }]
        bundle_value = bundle(value, copyright_text, common_text)
        target_record = bundle_value["files"].pop(COMMON_PATH)
        bundle_value["files"][target_path] = target_record
        bundle_value["files"][alias_path] = dict(target_record)
        value["files"][1]["fileName"] = "/" + target_path
        value["files"][1]["checksums"][0]["checksumValue"] = sha256_text(common_text)
        value["files"].append({
            "SPDXID": "SPDXRef-file-gpl-alias",
            "fileName": "/" + alias_path,
            "checksums": [{"algorithm": "SHA1", "checksumValue": "1" * 40}],
        })
        bundle_value["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()

        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, bundle_value)

    def test_bundle_alias_without_spdx_record_is_rejected(self) -> None:
        """Bundle 保留别名正文但 SPDX 已删除记录时，不能合成不存在的来源绑定。"""
        alias_path = "usr/share/common-licenses/GPL"
        target_path = "usr/share/common-licenses/GPL-3"
        common_text = "Synthetic GPL versioned license body.\n"
        copyright_text = "License: GPL-3\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GPL-3"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GPL-3",
            "name": "GPL-3",
            "extractedText": "NOASSERTION",
        }]
        bundle_value = bundle(value, copyright_text, common_text)
        target_record = bundle_value["files"].pop(COMMON_PATH)
        bundle_value["files"][target_path] = target_record
        bundle_value["files"][alias_path] = dict(target_record)
        value["files"][1]["fileName"] = "/" + target_path
        value["files"][1]["checksums"][0]["checksumValue"] = sha256_text(common_text)
        bundle_value["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()

        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, bundle_value)

    def test_common_reference_preserves_additional_terms_and_follows_chain(self) -> None:
        final_text = "Synthetic final license body.\n"
        pointer_text = "See /usr/share/common-licenses/FinalFixture for the complete license.\n"
        copyright_text = (
            "License: Fixture\n"
            " Additional attribution condition.\n"
            " See /" + COMMON_PATH + " for details.\n"
        )
        value = spdx()
        bundle_value = bundle(value, copyright_text, pointer_text)
        final_path = "usr/share/common-licenses/FinalFixture"
        bundle_value["files"][final_path] = {
            "text": final_text, "sha256": sha256_text(final_text),
        }
        value["files"].append({
            "SPDXID": "SPDXRef-file-final",
            "fileName": "/" + final_path,
            "checksums": [{"algorithm": "SHA256", "checksumValue": sha256_text(final_text)}],
        })
        bundle_value["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()
        enriched, mapping = self.enrich.enrich(value, bundle_value)
        record = enriched["hasExtractedLicensingInfos"][-1]
        self.assertIn("Additional attribution condition.", record["extractedText"])
        self.assertIn(final_text.strip(), record["extractedText"])
        source_paths = {item["source_path"] for item in mapping["mappings"][record["licenseId"]]["sources"]}
        self.assertIn(COPYRIGHT_PATH, source_paths)
        self.assertIn(final_path, source_paths)

    def test_copyright_notice_without_license_body_fails_closed(self) -> None:
        copyright_text = "License: Other\n GPL-family package copyright context.\n"
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-GPL-9"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-GPL-9",
            "name": "GPL-9",
            "extractedText": "NOASSERTION",
        }]
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, bundle(value, copyright_text))

    def test_explicit_public_domain_statement_is_bound_with_limited_scope(self) -> None:
        copyright_text = (
            "Files:\n passwd.master group.master\n"
            "License: public-domain\n"
            "Copyright: PD; Originally written by Ian Murdock.\n"
        )
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-public-domain"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-public-domain",
            "name": "public-domain",
            "extractedText": "NOASSERTION",
        }]
        enriched, mapping = self.enrich.enrich(value, bundle(value, copyright_text))
        record = enriched["hasExtractedLicensingInfos"][-1]
        self.assertIn("PD; Originally written by Ian Murdock.", record["extractedText"])
        source = mapping["mappings"][record["licenseId"]]["sources"][0]
        self.assertEqual(source["binding"], "dep5-public-domain-statement")

    def test_ordinary_copyright_line_is_not_public_domain_statement(self) -> None:
        copyright_text = (
            "License: public-domain\n"
            "Copyright: 2026 Synthetic Fixture Authors\n"
        )
        value = spdx()
        value["packages"][1]["licenseDeclared"] = "LicenseRef-public-domain"
        value["hasExtractedLicensingInfos"] = [{
            "licenseId": "LicenseRef-public-domain",
            "name": "public-domain",
            "extractedText": "NOASSERTION",
        }]
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, bundle(value, copyright_text))

    def test_terms_on_same_line_as_reference_are_preserved(self) -> None:
        common_text = "Synthetic common license full text.\n"
        condition = "This grant requires preserving the special fixture attribution notice."
        copyright_text = (
            "License: Fixture\n"
            " " + condition + " See /" + COMMON_PATH + " for base terms.\n"
        )
        value = spdx()
        enriched, mapping = self.enrich.enrich(
            value, bundle(value, copyright_text, common_text)
        )
        record = enriched["hasExtractedLicensingInfos"][-1]
        self.assertIn(condition, record["extractedText"])
        self.assertIn("Synthetic common license full text.", record["extractedText"])

    def test_spdx_sourceinfo_cannot_be_replaced_by_bundle_path(self) -> None:
        copyright_text = "License: Fixture\n Synthetic fixture license text.\n"
        other_text = "License: Example\n Different complete synthetic permission text.\n"
        value = spdx()
        source_bundle = bundle(value, copyright_text)
        other_path = "usr/share/doc/unrelated/copyright"
        source_bundle["files"][other_path] = {
            "text": other_text, "sha256": sha256_text(other_text),
        }
        value["files"].append({
            "SPDXID": "SPDXRef-file-unrelated",
            "fileName": "/" + other_path,
            "checksums": [{"algorithm": "SHA256", "checksumValue": sha256_text(other_text)}],
        })
        source_bundle["packages"][0]["copyright_path"] = other_path
        source_bundle["input_sha256"]["spdx"] = hashlib.sha256(spdx_bytes(value)).hexdigest()
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, source_bundle)

    def test_identity_mismatch_fails_closed(self) -> None:
        value = spdx()
        source_bundle = bundle(value, "License: Fixture\n Text.\n")
        source_bundle["worker_source_commit"] = "b" * 40
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, source_bundle)

    def test_bundle_file_checksum_and_package_version_mismatch_fail_closed(self) -> None:
        copyright_text = "License: Fixture\n Stable text.\n"
        value = spdx()
        source_bundle = bundle(value, copyright_text)
        source_bundle["files"][COPYRIGHT_PATH]["text"] += " Changed."
        source_bundle["files"][COPYRIGHT_PATH]["sha256"] = sha256_text(
            source_bundle["files"][COPYRIGHT_PATH]["text"]
        )
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, source_bundle)

        source_bundle = bundle(value, copyright_text)
        source_bundle["packages"][0]["version"] = "2.0"
        source_bundle["packages"][0]["purl"] = "pkg:deb/ubuntu/fixture@2.0?arch=amd64"
        with self.assertRaises(self.enrich.gate.GateError):
            self.enrich.enrich(value, source_bundle)

    def test_output_ids_are_stable_and_original_bytes_are_not_rewritten(self) -> None:
        copyright_text = "License: Fixture\n Stable text.\n"
        value = spdx()
        original = json.dumps(value, sort_keys=True).encode("utf-8")
        first, first_mapping = self.enrich.enrich(value, bundle(value, copyright_text))
        second, second_mapping = self.enrich.enrich(value, bundle(value, copyright_text))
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
            value = spdx()
            source_bundle = bundle(value, copyright_text)
            spdx_path.write_text(json.dumps(value))
            source_bundle["input_sha256"]["spdx"] = hashlib.sha256(spdx_path.read_bytes()).hexdigest()
            sources_path.write_text(json.dumps(source_bundle))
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
