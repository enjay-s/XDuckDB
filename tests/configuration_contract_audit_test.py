#!/usr/bin/env python3
"""配置文档合同审计器的聚焦测试。"""

from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import configuration_contract_audit as audit


class ConfigurationContractAuditTest(unittest.TestCase):
    """固定环境变量提取、章节归属和当前仓库合同。"""

    def test_extract_environment_variables(self) -> None:
        """验证只提取完整的 XDUCKDB 变量名并去重。"""
        source = "A=${XDUCKDB_A} B=$XDUCKDB_B XDUCKDB_A and XDUCKDB_C1"
        self.assertEqual(
            audit.extract_environment_variables(source),
            {"XDUCKDB_A", "XDUCKDB_B", "XDUCKDB_C1"},
        )

    def test_worker_variables_match_main_entrypoint(self) -> None:
        """验证进程入口合同来自 main.cpp，而不是全仓扫描结果。"""
        variables = audit.worker_process_variables(audit.MAIN_PATH.read_text(encoding="utf-8"))
        self.assertIn("XDUCKDB_TRINO_SHARED_SECRET", variables)
        self.assertIn("XDUCKDB_DUCKDB_MEMORY_BYTES", variables)
        self.assertNotIn("XDUCKDB_FIXTURE_READ_SECRET", variables)

    def test_missing_documented_variable_is_reported(self) -> None:
        """验证某个归属章节缺少变量时返回可定位失败。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            docs.mkdir()
            (docs / "configuration.md").write_text(
                "# Config\n\n## 节点、认证和传输\n\n| XDUCKDB_PRESENT |\n",
                encoding="utf-8",
            )
            original_contracts = audit.build_contracts
            audit.build_contracts = lambda repo_root=None: (
                audit.ConfigurationContract(
                    owner="worker-process",
                    variables=frozenset({"XDUCKDB_PRESENT", "XDUCKDB_MISSING"}),
                    section_markers=("## 节点、认证和传输",),
                ),
            )
            try:
                failures = audit.audit_configuration_contract(root)
            finally:
                audit.build_contracts = original_contracts

            self.assertEqual(len(failures), 1)
            self.assertIn("XDUCKDB_MISSING", failures[0])

    def test_current_repository_configuration_contract_passes(self) -> None:
        """验证当前进程、Compose 和 Runner 变量均已分类登记。"""
        self.assertEqual(audit.audit_configuration_contract(), [])

    def test_main_reports_contract_failure_with_exit_code_one(self) -> None:
        """验证合同失败时输出具体错误并返回非零退出码。"""
        original_audit = audit.audit_configuration_contract
        audit.audit_configuration_contract = lambda: ["worker-process XDUCKDB_MISSING is missing"]
        stderr = io.StringIO()
        try:
            with contextlib.redirect_stderr(stderr):
                exit_code = audit.main()
        finally:
            audit.audit_configuration_contract = original_audit

        self.assertEqual(exit_code, 1)
        self.assertIn("configuration contract audit FAILED", stderr.getvalue())
        self.assertIn("XDUCKDB_MISSING", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
