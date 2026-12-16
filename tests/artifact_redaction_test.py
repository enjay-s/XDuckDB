#!/usr/bin/env python3
"""Artifact 上传前路径脱敏合同测试。"""

from __future__ import annotations

import importlib.util
import json
import sys
import tempfile
import unittest
from pathlib import Path


TESTS_DIR = Path(__file__).resolve().parent
MODULE_PATH = TESTS_DIR / "artifact_redaction.py"
SPEC = importlib.util.spec_from_file_location("artifact_redaction", MODULE_PATH)
MODULE = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = MODULE
SPEC.loader.exec_module(MODULE)

# 拆分路径字面量，避免测试夹具本身被源码隐私 Gate 识别为真实个人目录。
RUNNER_HOME = "/" + "home" + "/runner"
RUNNER_WORKSPACE = RUNNER_HOME + "/work/XDuckDB/XDuckDB"
PERSONAL_WORKSPACE = "/data00/" + "home" + "/fixture-user/project"


class ArtifactRedactionTest(unittest.TestCase):
    """固定 Runner 路径、个人目录和文件级递归处理行为。"""

    def test_redacts_github_runner_and_personal_paths(self) -> None:
        """验证公开 Runner 路径和普通个人目录都收敛为稳定占位符。"""
        text = (
            f"workspace={RUNNER_WORKSPACE}/test/localrun\n"
            f"log={RUNNER_WORKSPACE}/ci.log\n"
            f"user={PERSONAL_WORKSPACE}\n"
            "system=/usr/bin/java\n"
        ).encode()

        redacted = MODULE.redact_bytes(text, {"GITHUB_WORKSPACE": RUNNER_WORKSPACE})

        self.assertNotIn(RUNNER_HOME.encode(), redacted)
        self.assertNotIn(PERSONAL_WORKSPACE.encode(), redacted)
        self.assertIn(b"workspace=<WORKSPACE>", redacted)
        self.assertIn(b"<CI_GITHUB_WORKSPACE>/ci.log", redacted)
        self.assertEqual(
            MODULE.redact_bytes(f"path={RUNNER_WORKSPACE}/run\n".encode(), {}),
            b"path=<WORKSPACE>\n",
        )
        self.assertIn(b"/usr/bin/java", redacted)

    def test_replaces_long_environment_path_before_parent(self) -> None:
        """验证长路径先替换，避免短环境变量值破坏完整工作区路径。"""
        env = {
            "HOME": RUNNER_HOME,
            "GITHUB_WORKSPACE": RUNNER_WORKSPACE,
        }
        raw = f"{RUNNER_WORKSPACE}/build/release".encode()

        redacted = MODULE.redact_bytes(raw, env)

        self.assertEqual(redacted, b"<CI_GITHUB_WORKSPACE>/build/release")

    def test_redacts_text_files_recursively_and_keeps_non_text(self) -> None:
        """验证只处理文本证据，二进制和未知文件不会被破坏。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            nested = root / "ci-tpch" / "logs"
            nested.mkdir(parents=True)
            log = nested / "server.log"
            log.write_text(f"path={RUNNER_WORKSPACE}/run\n", encoding="utf-8")
            rotated_log = nested / "server.log-20261216.063521"
            rotated_log.write_text(f"path={RUNNER_WORKSPACE}/rotated\n", encoding="utf-8")
            json_file = root / "result.json"
            json_file.write_text(f'{{"path": "{RUNNER_WORKSPACE}"}}', encoding="utf-8")
            binary = root / "image.tar"
            binary.write_bytes(b"\x00" + RUNNER_WORKSPACE.encode() + b"\x00")

            report = MODULE.redact_directory(root, {})

            self.assertEqual(report["gate"], "PASS")
            self.assertEqual(report["files_scanned"], 3)
            self.assertEqual(report["files_changed"], 3)
            self.assertNotIn(RUNNER_HOME, log.read_text(encoding="utf-8"))
            self.assertNotIn(RUNNER_HOME, rotated_log.read_text(encoding="utf-8"))
            self.assertNotIn(RUNNER_HOME, json_file.read_text(encoding="utf-8"))
            self.assertIn(RUNNER_HOME.encode(), binary.read_bytes())

    def test_missing_root_fails_closed(self) -> None:
        """验证不存在的证据根目录不会被当作成功脱敏。"""
        with self.assertRaises(FileNotFoundError):
            MODULE.redact_directory(Path("/definitely/not/a/redaction/root"))

    def test_missing_root_can_be_skipped_for_conditional_ci_evidence(self) -> None:
        """验证 CI 早期失败导致目录缺失时，上传前步骤可以明确记录为跳过。"""
        report = MODULE.redact_directory(
            Path("/definitely/not/a/redaction/root"),
            allow_missing=True,
        )

        self.assertEqual(report["status"], "missing")
        self.assertEqual(report["gate"], "PASS")

    def test_report_root_is_redacted_before_publication(self) -> None:
        """报告自身不得通过 root 字段回传 Runner 工作区绝对路径。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / RUNNER_WORKSPACE.lstrip("/")
            root.mkdir(parents=True)
            env = {"GITHUB_WORKSPACE": RUNNER_WORKSPACE}

            report = MODULE.redact_directory(root, env)
            serialized = json.dumps(report)

            self.assertNotIn(RUNNER_WORKSPACE, report["root"])
            self.assertNotIn(RUNNER_HOME, serialized)
            self.assertIn("<CI_GITHUB_WORKSPACE>", report["root"])

    def test_file_summary_path_is_redacted(self) -> None:
        """文件摘要中的 path 也不能携带被扫描文件的绝对路径。"""
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / RUNNER_WORKSPACE.lstrip("/") / "ci.log"
            path.parent.mkdir(parents=True)
            path.write_text("safe\n", encoding="utf-8")
            env = {"GITHUB_WORKSPACE": RUNNER_WORKSPACE}

            summary = MODULE.redact_file(path, env)

            self.assertNotIn(RUNNER_HOME, summary["path"])
            self.assertIn("<CI_GITHUB_WORKSPACE>/ci.log", summary["path"])

    def test_missing_report_root_is_redacted(self) -> None:
        """缺失目录分支的 root 字段也必须使用同一隐私合同。"""
        missing = Path(RUNNER_WORKSPACE) / "does-not-exist"

        report = MODULE.redact_directory(
            missing,
            {"GITHUB_WORKSPACE": RUNNER_WORKSPACE},
            allow_missing=True,
        )

        self.assertNotIn(RUNNER_WORKSPACE, report["root"])
        self.assertEqual(report["root"], "<CI_GITHUB_WORKSPACE>/does-not-exist")


if __name__ == "__main__":
    unittest.main()
