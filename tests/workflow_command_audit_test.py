#!/usr/bin/env python3
"""CI Python 脚本路径合同的聚焦测试。"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

from workflow_command_audit import (
    WORKFLOW_PATH,
    audit_workflow_commands,
    find_dotted_script_commands,
    find_python_script_commands,
)


class WorkflowCommandAuditTest(unittest.TestCase):
    def test_finds_slash_script_paths(self) -> None:
        workflow = """
        run: |
          python3 tests/contract_comment_audit.py
          PYTHONDONTWRITEBYTECODE=1 python3 tests/comment_token_audit.py src src
        """
        self.assertEqual(
            find_python_script_commands(workflow),
            ["tests/comment_token_audit.py", "tests/contract_comment_audit.py"],
        )

    def test_reports_missing_script_path(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            workflow_dir = root / ".github" / "workflows"
            workflow_dir.mkdir(parents=True)
            workflow_path = workflow_dir / "build.yml"
            workflow_path.write_text(
                "run: python3 tests/does_not_exist.py\n",
                encoding="utf-8",
            )

            import workflow_command_audit as audit

            original_root = audit.REPO_ROOT
            audit.REPO_ROOT = root
            try:
                failures = audit.audit_workflow_commands(workflow_path)
            finally:
                audit.REPO_ROOT = original_root

            self.assertEqual(len(failures), 1)
            self.assertIn("tests/does_not_exist.py", failures[0])

    def test_reports_dotted_direct_script_path(self) -> None:
        workflow = "python3 tests.contract_comment_audit.py\n"
        self.assertEqual(
            find_dotted_script_commands(workflow),
            ["tests.contract_comment_audit.py"],
        )

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            workflow_path = root / "build.yml"
            workflow_path.write_text(workflow, encoding="utf-8")

            import workflow_command_audit as audit

            original_root = audit.REPO_ROOT
            audit.REPO_ROOT = root
            try:
                failures = audit.audit_workflow_commands(workflow_path)
            finally:
                audit.REPO_ROOT = original_root

            self.assertEqual(len(failures), 1)
            self.assertIn("dotted script path", failures[0])

    def test_current_workflow_script_paths_exist(self) -> None:
        self.assertEqual(audit_workflow_commands(), [])

    def test_workflow_runs_docs_contract_gate(self) -> None:
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/docs_contract_audit.py", workflow_text)
        self.assertIn("tests.docs_contract_audit_test", workflow_text)

    def test_workflow_runs_header_contract_gate(self) -> None:
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/header_contract_audit.py", workflow_text)
        self.assertIn("tests.header_contract_audit_test", workflow_text)

    def test_workflow_runs_doc_freshness_gate(self) -> None:
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/doc_freshness_audit.py", workflow_text)
        self.assertIn("tests.doc_freshness_audit_test", workflow_text)

    def test_workflow_runs_final_image_grype_gate(self) -> None:
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/final_image_grype_gate.py", workflow_text)
        self.assertIn("test/localrun/ci-final-image-supply-chain/final-image-grype.json", workflow_text)

    def test_native_compose_wires_runtime_secret_handshake_to_stream_filter(self) -> None:
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("export XDUCKDB_REDACTION_HANDSHAKE=1", workflow_text)
        self.assertIn("deploy/native-iceberg/run_demo.py --redact-stream", workflow_text)
        self.assertIn("tee test/localrun/ci-native-compose/run.log", workflow_text)

    def test_java_reference_logs_pass_through_stream_redactor(self) -> None:
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn(
            "docker compose -f deploy/java-reference/compose.yaml logs --no-color",
            workflow_text,
        )
        self.assertIn("set -o pipefail", workflow_text)
        self.assertIn(
            "test/localrun/java-reference/compose.log",
            workflow_text,
        )
        java_step = workflow_text.split("name: 收集容器日志", 1)[1].split(
            "uses: actions/upload-artifact@v4", 1
        )[0]
        self.assertIn("deploy/native-iceberg/run_demo.py --redact-stream", java_step)


if __name__ == "__main__":
    unittest.main()
