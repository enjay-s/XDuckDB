#!/usr/bin/env python3
"""验证正文来源归集的精确身份、只读计划和恶意归档拒绝边界。"""

from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tests.final_image_license_gate_test import document


TESTS_DIR = Path(__file__).resolve().parent
COMMIT = "a" * 40
COPYRIGHT = b"License: Fixture\n Synthetic unit-test text, not a real license.\n"
COMMON = b"Synthetic shared license for unit tests only.\n"
STATUS = b"Package: fixture-package\nStatus: install ok installed\nArchitecture: amd64\nVersion: 1.0\n\n"
COPYRIGHT_PATH = "usr/share/doc/fixture-package/copyright"
COMMON_PATH = "usr/share/common-licenses/Fixture"
ALIAS_PATH = "usr/share/common-licenses/GPL"
ALIAS_TARGET_PATH = "usr/share/common-licenses/GPL-3"
ALIAS_TEXT = b"Synthetic GPL alias text for unit tests only.\n"
ZERO_SHA1 = "0" * 40


def inputs() -> tuple[dict, dict, dict[str, bytes]]:
    """构造合同样本，明确不能用作任何真实镜像的许可证证据。"""
    spdx = document()
    spdx["packages"][0]["versionInfo"] = COMMIT
    package = spdx["packages"][1]
    package["versionInfo"] = "1.0"
    package["sourceInfo"] = f"acquired package info from DPKG DB: /var/lib/dpkg/status, /{COPYRIGHT_PATH}"
    package["externalRefs"] = [{
        "referenceType": "purl",
        "referenceLocator": "pkg:deb/ubuntu/fixture-package@1.0?arch=amd64&distro=ubuntu-24.04",
    }]
    contents = {COPYRIGHT_PATH: COPYRIGHT, COMMON_PATH: COMMON, "var/lib/dpkg/status": STATUS}
    spdx["files"] = [
        {"SPDXID": f"SPDXRef-file-{index}", "fileName": path,
         "checksums": [{"algorithm": "SHA256", "checksumValue": hashlib.sha256(data).hexdigest()}]}
        for index, (path, data) in enumerate(contents.items()) if path != "var/lib/dpkg/status"
    ]
    identity = {"worker_source_commit": COMMIT, "worker_source_dirty": False,
                "image_id": "sha256:" + "b" * 64, "image_tag": f"fixture:{COMMIT}"}
    return spdx, identity, contents


def archive(path: Path, contents: dict[str, bytes], extra: tarfile.TarInfo | None = None) -> None:
    """创建受控 tar 样本；测试恶意成员时只写 header，不在磁盘创建链接。"""
    with tarfile.open(path, "w") as stream:
        for name, data in contents.items():
            member = tarfile.TarInfo(name)
            member.size = len(data)
            stream.addfile(member, io.BytesIO(data))
        if extra:
            stream.addfile(extra)


class LicenseSourcesTest(unittest.TestCase):
    """证明来源归集不会修改 SPDX，也不会用错包版本或放行损坏正文。"""

    @classmethod
    def setUpClass(cls) -> None:
        """加载当前产品候选实现，保证测试不误用其他目录的模块。"""
        spec = importlib.util.spec_from_file_location("license_sources", TESTS_DIR / "final_image_license_sources.py")
        cls.sources = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.sources)

    def invoke(self, directory: Path, *mode: str) -> tuple[int, dict]:
        """捕获有界 CLI 摘要，正文与宿主路径不得进入日志。"""
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            result = self.sources.main([
                "--spdx", str(directory / "spdx.json"), "--identity", str(directory / "identity.json"),
                "--archive", str(directory / "sources.tar"), "--output", str(directory / "bundle.json"),
                *mode,
            ])
        summary = json.loads(output.getvalue())
        self.assertNotIn("Synthetic", output.getvalue())
        self.assertNotIn(str(directory), output.getvalue())
        return result, summary

    def setup_inputs(self, directory: Path, mutate=None, extra=None) -> None:
        """物化输入样本，调用方可以注入一个确定性的失败条件。"""
        spdx, identity, contents = inputs()
        if mutate:
            mutate(spdx, identity, contents)
        (directory / "spdx.json").write_text(json.dumps(spdx))
        (directory / "identity.json").write_text(json.dumps(identity))
        archive(directory / "sources.tar", contents, extra)

    def test_plan_is_read_only_apply_is_exclusive_and_spdx_is_unchanged(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory)
            before = (directory / "spdx.json").read_bytes()
            code, summary = self.invoke(directory, "--dry-run")
            self.assertEqual(code, 0, summary)
            self.assertFalse((directory / "bundle.json").exists())
            code, summary = self.invoke(directory, "--apply")
            self.assertEqual(code, 0, summary)
            bundle = json.loads((directory / "bundle.json").read_text())
            self.assertEqual(bundle["status"], "SOURCES_COLLECTED_NOT_LICENSE_CLEARED")
            self.assertEqual(bundle["packages"][0]["version"], "1.0")
            self.assertEqual(bundle["files"][COPYRIGHT_PATH]["text"], COPYRIGHT.decode())
            self.assertEqual(bundle["license_ref_mapping"], "NOT_ASSESSED")
            self.assertEqual(before, (directory / "spdx.json").read_bytes())
            self.assertEqual(self.invoke(directory, "--apply")[0], 2)

    def test_rejects_mismatched_version_architecture_checksum_and_identity(self) -> None:
        mutations = [
            lambda s, i, c: c.update({"var/lib/dpkg/status": STATUS.replace(b"1.0", b"2.0")}),
            lambda s, i, c: c.update({"var/lib/dpkg/status": STATUS.replace(b"amd64", b"arm64")}),
            lambda s, i, c: c.update({COPYRIGHT_PATH: b"altered text"}),
            lambda s, i, c: i.update(worker_source_commit="c" * 40),
            lambda s, i, c: i.update(worker_source_dirty=True),
            lambda s, i, c: s["packages"][1].update(sourceInfo="no copyright provenance"),
            lambda s, i, c: s["files"][0].update(checksums=[]),
        ]
        for mutation in mutations:
            with self.subTest(mutation=mutation), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                self.setup_inputs(directory, mutation)
                self.assertEqual(self.invoke(directory, "--apply")[0], 2)
                self.assertFalse((directory / "bundle.json").exists())

    def test_rejects_missing_placeholder_and_invalid_utf8_sources(self) -> None:
        for payload in (None, b"", b"NOASSERTION\n", b"NONE", b"\xff", b"abc\0def"):
            def mutate(spdx, identity, contents):
                """同步样本摘要，确保失败来自正文合同而非仅来自哈希不匹配。"""
                if payload is None:
                    contents.pop(COPYRIGHT_PATH)
                else:
                    contents[COPYRIGHT_PATH] = payload
                    spdx["files"][0]["checksums"][0]["checksumValue"] = hashlib.sha256(payload).hexdigest()
            with self.subTest(payload=payload), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                self.setup_inputs(directory, mutate)
                self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)

    def test_rejects_archive_traversal_links_duplicates_and_special_files(self) -> None:
        for name, kind in (
            ("../private-data", tarfile.REGTYPE), ("/absolute", tarfile.REGTYPE),
            (COPYRIGHT_PATH, tarfile.REGTYPE), ("link", tarfile.SYMTYPE),
            ("hardlink", tarfile.LNKTYPE), ("pipe", tarfile.FIFOTYPE),
        ):
            member = tarfile.TarInfo(name)
            member.type, member.linkname = kind, "/private-data"
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                self.setup_inputs(directory, extra=member)
                self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)

    def test_rejects_duplicate_dpkg_stanzas_and_resource_limits(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory, lambda s, i, c: c.update({"var/lib/dpkg/status": STATUS * 2}))
            self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)
            self.setup_inputs(directory)
            for limit in ("MAX_ARCHIVE_BYTES", "MAX_MEMBER_BYTES", "MAX_TOTAL_TEXT_BYTES", "MAX_MEMBERS"):
                with self.subTest(limit=limit), mock.patch.object(self.sources, limit, 1):
                    self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)

    def test_workflow_collects_by_frozen_image_with_no_network_before_license_gate(self) -> None:
        workflow = (TESTS_DIR.parent / ".github/workflows/build.yml").read_text()
        job = workflow.split("\n  final-image-supply-chain:", 1)[1].split("\n  java-reference:", 1)[0]
        self.assertIn("python3 tests/final_image_license_sources.py", job)
        self.assertIn("--network none --read-only --cap-drop ALL", job)
        self.assertIn('IMAGE_ID=$(cat "$OUT_DIR/image-id.txt")', job)
        self.assertIn("--dry-run", job)
        self.assertIn("--apply", job)
        self.assertIn("license-sources.json", job)
        self.assertIn('find /usr/share/doc -path "*/copyright" -type f', job)
        self.assertLess(job.index("python3 tests/final_image_license_sources.py"),
                        job.index("python3 tests/final_image_license_gate.py"))
        self.assertNotIn("continue-on-error:", job)
        self.assertLess(job.index("python3 tests/final_image_license_sources.py"),
                        job.index("python3 tests/final_image_license_enrich.py"))
        self.assertLess(job.index("python3 tests/final_image_license_enrich.py"),
                        job.index("python3 tests/final_image_license_gate.py"))

    def test_accepts_zero_sha1_version_alias_when_dereferenced_archive_matches_target(self) -> None:
        def mutate(spdx, identity, contents):
            """加入 Syft 符号链接别名记录和版本化目标，模拟 Ubuntu 公共许可证布局。"""
            contents[ALIAS_PATH] = ALIAS_TEXT
            contents[ALIAS_TARGET_PATH] = ALIAS_TEXT
            spdx["files"].extend([
                {
                    "SPDXID": "SPDXRef-file-alias",
                    "fileName": ALIAS_PATH,
                    "checksums": [{"algorithm": "SHA1", "checksumValue": ZERO_SHA1}],
                },
                {
                    "SPDXID": "SPDXRef-file-alias-target",
                    "fileName": ALIAS_TARGET_PATH,
                    "checksums": [
                        {"algorithm": "SHA1", "checksumValue": "a" * 40},
                        {"algorithm": "SHA256",
                         "checksumValue": hashlib.sha256(ALIAS_TEXT).hexdigest()},
                    ],
                },
            ])

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory, mutate)
            code, summary = self.invoke(directory, "--dry-run")
            self.assertEqual(code, 0, summary)
            code, summary = self.invoke(directory, "--apply")
            self.assertEqual(code, 0, summary)
            bundle = json.loads((directory / "bundle.json").read_text())
            self.assertEqual(bundle["files"][ALIAS_PATH]["sha256"],
                             bundle["files"][ALIAS_TARGET_PATH]["sha256"])
            self.assertEqual(bundle["files"][ALIAS_PATH]["bytes"], len(ALIAS_TEXT))

    def test_rejects_alias_without_target_or_matching_archive_content(self) -> None:
        missing_target = lambda s, i, c: (
            c.update({ALIAS_PATH: ALIAS_TEXT}),
            s["files"].append({
                "SPDXID": "SPDXRef-file-alias",
                "fileName": ALIAS_PATH,
                "checksums": [{"algorithm": "SHA1", "checksumValue": ZERO_SHA1}],
            }),
        )
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory, missing_target)
            self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)

        def altered_archive(spdx, identity, contents):
            """目标摘要与归档别名正文不一致时必须继续失败关闭。"""
            contents[ALIAS_PATH] = ALIAS_TEXT
            contents[ALIAS_TARGET_PATH] = b"Different target text.\n"
            spdx["files"].extend([
                {
                    "SPDXID": "SPDXRef-file-alias",
                    "fileName": ALIAS_PATH,
                    "checksums": [{"algorithm": "SHA1", "checksumValue": ZERO_SHA1}],
                },
                {
                    "SPDXID": "SPDXRef-file-alias-target",
                    "fileName": ALIAS_TARGET_PATH,
                    "checksums": [{"algorithm": "SHA256",
                                   "checksumValue": hashlib.sha256(ALIAS_TEXT).hexdigest()}],
                },
            ])

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory, altered_archive)
            self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)

    def test_rejects_unknown_common_license_without_sha256(self) -> None:
        def mutate(spdx, identity, contents):
            """非合同别名即使只有占位摘要也不能获得映射豁免。"""
            contents["usr/share/common-licenses/Mystery"] = COMMON
            spdx["files"].append({
                "SPDXID": "SPDXRef-file-mystery",
                "fileName": "usr/share/common-licenses/Mystery",
                "checksums": [{"algorithm": "SHA1", "checksumValue": ZERO_SHA1}],
            })

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory, mutate)
            self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)

    def test_rejects_duplicate_placeholder_alias_records(self) -> None:
        def mutate(spdx, identity, contents):
            """同一别名出现两条歧义记录时，不能靠集合去重放行。"""
            contents[ALIAS_PATH] = ALIAS_TEXT
            contents[ALIAS_TARGET_PATH] = ALIAS_TEXT
            alias_record = {
                "SPDXID": "SPDXRef-file-alias",
                "fileName": ALIAS_PATH,
                "checksums": [{"algorithm": "SHA1", "checksumValue": ZERO_SHA1}],
            }
            spdx["files"].extend([
                alias_record,
                dict(alias_record, SPDXID="SPDXRef-file-alias-duplicate"),
                {
                    "SPDXID": "SPDXRef-file-alias-target",
                    "fileName": ALIAS_TARGET_PATH,
                    "checksums": [{
                        "algorithm": "SHA256",
                        "checksumValue": hashlib.sha256(ALIAS_TEXT).hexdigest(),
                    }],
                },
            ])

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            self.setup_inputs(directory, mutate)
            self.assertEqual(self.invoke(directory, "--dry-run")[0], 2)


if __name__ == "__main__":
    unittest.main()
