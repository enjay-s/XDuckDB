#!/usr/bin/env python3
"""运行文件 SBOM 身份门禁和 workflow 接线测试。"""

from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parent


def load_gate():
    """从测试目录加载门禁模块。"""
    spec = importlib.util.spec_from_file_location(
        "final_image_runtime_sbom_gate",
        TESTS_DIR / "final_image_runtime_sbom_gate.py",
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


GATE = load_gate()


def fingerprint(name: str, digest: str) -> str:
    """构造一条与运行文件路径和摘要绑定的镜像指纹记录。"""
    return f"{digest}  /usr/local/{name}\n"


def spdx_document(digests: dict[str, str] | None = None) -> dict:
    """构造三份运行文件齐全的最小 SPDX。"""
    digests = digests or {
        "usr/local/bin/xduckdb-local-worker": "a" * 64,
        "usr/local/lib/libduckdb.so": "b" * 64,
        "usr/local/lib/httpfs.duckdb_extension": "c" * 64,
    }
    files = []
    for index, name in enumerate(GATE.RUNTIME_FILES):
        files.append({
            "SPDXID": f"SPDXRef-File-{index}",
            "fileName": "/" + name,
            "checksums": [
                {"algorithm": "SHA1", "checksumValue": "1" * 40},
                {"algorithm": "SHA256", "checksumValue": digests[name]},
            ],
        })
    return {"spdxVersion": "SPDX-2.3", "SPDXID": "SPDXRef-DOCUMENT", "files": files}


class RuntimeSbomGateTest(unittest.TestCase):
    """验证摘要匹配、占位拒绝和结构边界。"""

    def test_accepts_unique_nonzero_sha256_matching_fingerprints(self) -> None:
        fingerprints = {
            name: value for name, value in (
                ("usr/local/bin/xduckdb-local-worker", "a" * 64),
                ("usr/local/lib/libduckdb.so", "b" * 64),
                ("usr/local/lib/httpfs.duckdb_extension", "c" * 64),
            )
        }
        result = GATE.audit(spdx_document(), fingerprints)
        self.assertEqual(result["gate"], "PASS_RUNTIME_SBOM_IDENTITY")
        self.assertEqual(result["files_bound"], 3)
        self.assertEqual(result["findings"], [])

    def test_rejects_missing_sha256_placeholder_and_mismatch(self) -> None:
        fingerprints = {
            "usr/local/bin/xduckdb-local-worker": "a" * 64,
            "usr/local/lib/libduckdb.so": "b" * 64,
            "usr/local/lib/httpfs.duckdb_extension": "c" * 64,
        }
        for mutate, expected_category in (
            (
                lambda doc: doc["files"][0]["checksums"].pop(),
                "missing_sha256",
            ),
            (
                lambda doc: doc["files"][1]["checksums"][1].__setitem__(
                    "checksumValue", "0" * 64
                ),
                "placeholder_checksum",
            ),
            (
                lambda doc: doc["files"][2]["checksums"][1].__setitem__(
                    "checksumValue", "d" * 64
                ),
                "runtime_sha256_mismatch",
            ),
        ):
            with self.subTest(category=expected_category):
                document = spdx_document()
                mutate(document)
                result = GATE.audit(document, fingerprints)
                self.assertEqual(result["gate"], "FAIL_RUNTIME_SBOM_IDENTITY")
                self.assertIn(expected_category, {
                    finding["category"] for finding in result["findings"]
                })

    def test_rejects_missing_duplicate_and_unsafe_file_names(self) -> None:
        fingerprints = {
            name: "a" * 64 for name in GATE.RUNTIME_FILES
        }
        document = spdx_document()
        document["files"].pop()
        result = GATE.audit(document, fingerprints)
        self.assertIn("missing_runtime_file", {
            item["category"] for item in result["findings"]
        })

        document = spdx_document()
        duplicate = dict(document["files"][0])
        duplicate["SPDXID"] = "SPDXRef-File-Duplicate"
        document["files"].append(duplicate)
        result = GATE.audit(document, fingerprints)
        self.assertIn("duplicate_runtime_file", {
            item["category"] for item in result["findings"]
        })

        with self.assertRaises(GATE.GateError):
            GATE.normalize_file_name("../../etc/passwd")

    def test_rejects_malformed_target_fingerprint(self) -> None:
        """目标文件路径上的损坏摘要不能被当作无关系统记录忽略。"""
        raw = (
            "a" * 64 + "  /usr/local/bin/xduckdb-local-worker\n"
            "b" * 64 + "  /usr/local/lib/libduckdb.so\n"
            "c" * 64 + "  /usr/local/lib/httpfs.duckdb_extension\n"
            "broken  /usr/local/bin/xduckdb-local-worker\n"
        ).encode()
        with self.assertRaises(GATE.GateError):
            GATE.parse_fingerprints(raw)

    def test_rejects_nonstandard_json_constant(self) -> None:
        """NaN 等非标准 JSON 常量不能进入 SBOM 验收。"""
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "spdx.json"
            path.write_text('{"extra": NaN}', encoding="utf-8")
            with self.assertRaises(GATE.GateError):
                GATE.read_limited_json(path, GATE.MAX_SPDX_BYTES)

    def test_size_is_checked_before_reading_oversize_json(self) -> None:
        """声明超过预算的文件必须在读取正文前拒绝。"""
        path = mock.Mock(spec=Path)
        path.is_symlink.return_value = False
        path.is_file.return_value = True
        path.stat.return_value = mock.Mock(st_size=GATE.MAX_SPDX_BYTES + 1)
        path.read_bytes.return_value = b"{}"
        with self.assertRaises(GATE.GateError):
            GATE.read_limited_json(path, GATE.MAX_SPDX_BYTES)
        path.read_bytes.assert_not_called()

    def test_cli_uses_exit_codes_and_does_not_print_paths(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            spdx_path = directory / "spdx.json"
            fingerprint_path = directory / "fingerprints.txt"
            spdx_path.write_text(json.dumps(spdx_document()), encoding="utf-8")
            fingerprint_path.write_text(
                fingerprint("bin/xduckdb-local-worker", "a" * 64)
                + fingerprint("lib/libduckdb.so", "b" * 64)
                + fingerprint("lib/httpfs.duckdb_extension", "c" * 64),
                encoding="utf-8",
            )
            passing = subprocess.run(
                [
                    sys.executable,
                    str(TESTS_DIR / "final_image_runtime_sbom_gate.py"),
                    "--spdx", str(spdx_path),
                    "--fingerprints", str(fingerprint_path),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(passing.returncode, 0, passing.stdout + passing.stderr)
            self.assertEqual(
                json.loads(passing.stdout)["gate"],
                "PASS_RUNTIME_SBOM_IDENTITY",
            )
            self.assertNotIn(str(directory), passing.stdout + passing.stderr)

            spdx_path.write_text("{invalid", encoding="utf-8")
            invalid = subprocess.run(
                [
                    sys.executable,
                    str(TESTS_DIR / "final_image_runtime_sbom_gate.py"),
                    "--spdx", str(spdx_path),
                    "--fingerprints", str(fingerprint_path),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(invalid.returncode, 2)

    def test_cli_oserror_uses_redacted_category(self) -> None:
        """读取失败的 CLI 报告不能携带底层路径或异常正文。"""
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            spdx_path = directory / "missing.json"
            fingerprint_path = directory / "fingerprints.txt"
            fingerprint_path.write_text("unused\n", encoding="utf-8")
            result = subprocess.run(
                [
                    sys.executable,
                    str(TESTS_DIR / "final_image_runtime_sbom_gate.py"),
                    "--spdx", str(spdx_path),
                    "--fingerprints", str(fingerprint_path),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(result.returncode, 2)
            report = json.loads(result.stdout)
            self.assertEqual(report["error_category"], "invalid_input_file")
            self.assertNotIn(str(directory), result.stdout + result.stderr)


class RuntimeSbomWorkflowTest(unittest.TestCase):
    """确保 Syft 配置和阻断门禁真实接入最终镜像 Job。"""

    def test_workflow_uses_all_file_metadata_and_blocking_gate(self) -> None:
        workflow = (REPO_ROOT / ".github/workflows/build.yml").read_text(encoding="utf-8")
        job = workflow.split("  final-image-supply-chain:", 1)[1].split(
            "  java-reference:", 1
        )[0]
        self.assertIn("config: .syft.yaml", job)
        self.assertIn("tests/final_image_runtime_sbom_gate.py", job)
        self.assertIn("runtime-sbom-gate.json", job)
        self.assertIn("runtime-sbom-gate.sha256", job)
        self.assertNotIn("continue-on-error:", job)

        config = (REPO_ROOT / ".syft.yaml").read_text(encoding="utf-8")
        self.assertIn("selection: all", config)
        self.assertIn("- sha256", config)
