#!/usr/bin/env python3
"""CI Python 脚本路径合同的聚焦测试。"""

from __future__ import annotations

import re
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
    audit_all_workflows,
    find_dotted_script_commands,
    find_unpinned_action_uses,
    find_python_script_commands,
)


class WorkflowCommandAuditTest(unittest.TestCase):
    """固定 workflow Python 脚本路径解析和 CI 接线检查。"""
    def test_finds_slash_script_paths(self) -> None:
        """验证 workflow 中的 tests/script.py 路径能被提取。"""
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
        """验证引用不存在脚本时报告 workflow 路径和脚本路径。"""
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
        """验证 tests.module 形式的点号命令会被识别为错误。"""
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

    def test_reports_unpinned_external_action(self) -> None:
        """验证浮动 tag 或短 SHA 会被供应链门禁拒绝。"""
        workflow = """
        jobs:
          example:
            steps:
              - uses: actions/checkout@v4
              - uses: actions/upload-artifact@v4.6.2
              - uses: actions/setup-python@abc123
        """
        failures = find_unpinned_action_uses(workflow)
        self.assertEqual(len(failures), 3)
        self.assertIn("actions/checkout@v4", failures[0])
        self.assertIn("actions/upload-artifact@v4.6.2", failures[1])
        self.assertIn("actions/setup-python@abc123", failures[2])

    def test_accepts_pinned_sha_local_and_docker_actions(self) -> None:
        """验证完整 SHA、本地 Action 和 Docker Action 不被误报。"""
        workflow = """
        jobs:
          example:
            steps:
              - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262 # v4.4.0
              - uses: ./.github/actions/setup
              - uses: docker://ubuntu:24.04
              # - uses: actions/checkout@v4
        """
        self.assertEqual(find_unpinned_action_uses(workflow), [])

    def test_current_workflow_script_paths_exist(self) -> None:
        """验证当前 workflow 引用的全部脚本路径真实存在。"""
        self.assertEqual(audit_workflow_commands(), [])

    def test_all_workflows_pass_command_and_action_contracts(self) -> None:
        """验证 `.github/workflows` 下所有 workflow 都满足路径和 SHA pin 合同。"""
        self.assertEqual(audit_all_workflows(), [])

    def test_workflow_runs_docs_contract_gate(self) -> None:
        """验证 CI 已接线文档合同审计。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/docs_contract_audit.py", workflow_text)
        self.assertIn("tests.docs_contract_audit_test", workflow_text)

    def test_workflow_runs_source_privacy_gate(self) -> None:
        """验证源码隐私扫描及其负向测试位于供应链 Job，且不能忽略失败。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        supply_chain = workflow_text.split("  supply-chain:", 1)[1].split("  test:", 1)[0]
        self.assertIn("python3 tests/source_privacy_audit.py", supply_chain)
        self.assertIn("python3 -m unittest tests.source_privacy_audit_test", supply_chain)
        self.assertNotIn("continue-on-error:", supply_chain)
        self.assertNotIn("|| true", supply_chain)

    def test_workflow_runs_header_contract_gate(self) -> None:
        """验证 CI 已接线头文件合同审计。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/header_contract_audit.py", workflow_text)
        self.assertIn("tests.header_contract_audit_test", workflow_text)

    def test_workflow_runs_doc_freshness_gate(self) -> None:
        """验证 CI 已接线文档新鲜度审计。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/doc_freshness_audit.py", workflow_text)
        self.assertIn("tests.doc_freshness_audit_test", workflow_text)

    def test_workflow_runs_python_docstring_gate(self) -> None:
        """验证 CI 已接线 Python docstring 合同审计及其聚焦测试。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/python_docstring_audit.py", workflow_text)
        self.assertIn("tests.python_docstring_audit_test", workflow_text)

    def test_workflow_runs_final_image_grype_gate(self) -> None:
        """验证 CI 已接线最终镜像 Grype 门禁。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("python3 tests/final_image_grype_gate.py", workflow_text)
        self.assertIn("test/localrun/ci-final-image-supply-chain/final-image-grype.json", workflow_text)

    def test_workflow_installs_pinned_grype_and_keeps_python_gate_ownership(self) -> None:
        """验证 Grype 安装可复现，且阻断判定仍归自定义 Python Gate。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        job = workflow_text.split("  final-image-supply-chain:", 1)[1].split(
            "\n  java-reference:", 1
        )[0]
        self.assertNotIn("anchore/scan-action", job)
        self.assertIn("GRYPE_VERSION: v0.97.1", job)
        self.assertIn(
            "GRYPE_SHA256: 6215a5900dff667751503f68e4f475390e122938d15f1e4a1dc2eb044c57ff7b",
            job,
        )
        self.assertIn(
            "https://github.com/anchore/grype/releases/download/$GRYPE_VERSION/"
            "grype_${GRYPE_VERSION#v}_linux_amd64.tar.gz",
            job,
        )
        self.assertIn("sha256sum --check --strict", job)
        self.assertIn('tar -xzf "$archive" -C "$OUT_DIR/grype-bin" grype', job)
        self.assertIn('"$OUT_DIR/grype-bin/grype" version', job)
        scan_command = job.split("- name: 扫描最终镜像漏洞", 1)[1].split(
            "- name: 汇总供应链产物校验和", 1
        )[0]
        self.assertIn("--output json", scan_command)
        self.assertIn("--file \"$OUT_DIR/final-image-grype.json\"", scan_command)
        self.assertIn("--scope squashed", scan_command)
        self.assertNotIn("--fail-on", scan_command)
        self.assertLess(
            job.index("扫描最终镜像漏洞"),
            job.index("阻断最终镜像 Critical/High 漏洞"),
        )

    def test_native_compose_wires_runtime_secret_handshake_to_stream_filter(self) -> None:
        """验证 Compose Runner 的脱敏握手已接入日志过滤器。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertIn("export XDUCKDB_REDACTION_HANDSHAKE=1", workflow_text)
        self.assertIn("deploy/native-iceberg/run_demo.py --redact-stream", workflow_text)
        self.assertIn("tee test/localrun/ci-native-compose/run.log", workflow_text)

    def test_java_reference_logs_pass_through_stream_redactor(self) -> None:
        """验证 Java Reference 日志也经过同一流式脱敏器。"""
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
            "uses: actions/upload-artifact@", 1
        )[0]
        self.assertIn("deploy/native-iceberg/run_demo.py --redact-stream", java_step)

    def test_every_artifact_job_runs_pre_upload_path_redaction(self) -> None:
        """验证四个 Artifact Job 都在上传前执行统一路径脱敏并保存报告。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        expected_jobs = {
            "test": (
                "ci-iceberg-jdbc",
                "ci-iceberg-s3",
                "ci-tpch-tiny",
                "ci-tpch-sf1-rest",
            ),
            "native-compose": "test/localrun/ci-native-compose",
            "final-image-supply-chain": "test/localrun/ci-final-image-supply-chain",
            "java-reference": "test/localrun/java-reference",
        }
        for job_name, root_argument in expected_jobs.items():
            job = workflow_text.split(f"  {job_name}:", 1)[1]
            next_job = re.search(r"\n  [A-Za-z0-9_-]+:", job)
            if next_job:
                job = job[: next_job.start()]
            self.assertIn("tests/artifact_redaction.py", job, job_name)
            if isinstance(root_argument, tuple):
                for root in root_argument:
                    self.assertIn(root, job, job_name)
            else:
                self.assertIn(root_argument, job, job_name)
            redaction_position = job.index("tests/artifact_redaction.py")
            upload_position = job.index("uses: actions/upload-artifact@")
            self.assertLess(redaction_position, upload_position, job_name)
            self.assertIn("artifact-redaction.json", job, job_name)


    def test_final_image_redaction_rebuilds_sidecars_without_checksum_report(self) -> None:
        """Final Image 脱敏后必须重建 sidecar，且不能把脱敏报告写入总清单。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        job = workflow_text.split("  final-image-supply-chain:", 1)[1].split(
            "\n  java-reference:", 1
        )[0]
        redaction_step = job.split("- name: 上传前脱敏最终镜像证据路径", 1)[1].split(
            "- uses: actions/upload-artifact@", 1
        )[0]
        manifest_command = redaction_step.split(
            "sha256sum identity.json", 1
        )[1].split("> SHA256SUMS", 1)[0]
        self.assertNotIn("artifact-redaction.json", manifest_command)
        self.assertIn(
            "sha256sum runtime-sbom-gate.json > runtime-sbom-gate.sha256",
            redaction_step,
        )
        self.assertIn(
            "sha256sum runtime-owner-binding.json > runtime-owner-binding.sha256",
            redaction_step,
        )
        self.assertIn(
            "sha256sum license-sources.json > license-sources.sha256",
            redaction_step,
        )
        self.assertIn(
            "sha256sum final-image.license-enriched.spdx.json license-enrichment.json",
            redaction_step,
        )
        self.assertIn(
            "sha256sum license-content-gate.json > license-content-gate.sha256",
            redaction_step,
        )
        redaction_position = redaction_step.index("tests/artifact_redaction.py")
        sidecar_position = redaction_step.index("sha256sum runtime-sbom-gate.json")
        self.assertLess(redaction_position, sidecar_position)

    def test_current_workflow_pins_every_external_action(self) -> None:
        """验证当前 workflow 的全部外部 Action 都固定到完整 commit SHA。"""
        workflow_text = WORKFLOW_PATH.read_text(encoding="utf-8")
        self.assertEqual(find_unpinned_action_uses(workflow_text), [])

    def test_all_workflow_files_pin_external_actions(self) -> None:
        """验证所有 workflow 文件的外部 Action 都固定到完整 commit SHA。"""
        workflow_dir = WORKFLOW_PATH.parent
        for workflow_path in sorted(workflow_dir.glob("*.yml")) + sorted(workflow_dir.glob("*.yaml")):
            with self.subTest(workflow=workflow_path.name):
                failures = find_unpinned_action_uses(workflow_path.read_text(encoding="utf-8"))
                self.assertEqual(failures, [])


if __name__ == "__main__":
    unittest.main()
