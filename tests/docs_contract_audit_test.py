#!/usr/bin/env python3
"""文档链接与 HTTP 路由合同审计的聚焦测试。"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import docs_contract_audit as audit


class DocsContractAuditTest(unittest.TestCase):
    """固定 Markdown 链接、路由、源码路径和 SVG 合同审计行为。"""
    def test_route_contracts_are_unique_and_nonempty(self) -> None:
        """验证路由合同非空且方法和路径组合唯一。"""
        keys = [(item.method, item.path) for item in audit.ROUTE_CONTRACTS]
        self.assertGreaterEqual(len(keys), 10)
        self.assertEqual(len(keys), len(set(keys)))

    def test_doc_path_conversion(self) -> None:
        """验证仓库路径到文档链接路径的转换规则。"""
        self.assertEqual(
            audit.route_template_to_doc_path("/v1/task/:task/results/:buffer/:token"),
            "/v1/task/{task}/results/{buffer}/{token}",
        )

    def test_missing_relative_link_is_reported(self) -> None:
        """验证 Markdown 相对链接目标不存在时报告文件和行号。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            docs.mkdir()
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (docs / "guide.md").write_text("[missing](missing.md)\n", encoding="utf-8")

            failures, relative_link_count = audit.audit_relative_links(root)

            self.assertEqual(len(failures), 1)
            self.assertEqual(relative_link_count, 1)
            self.assertIn("missing.md", failures[0])

    def test_external_and_anchor_links_are_not_checked_as_files(self) -> None:
        """验证外部链接和纯锚点不会被当作本地文件检查。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            docs.mkdir()
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (docs / "guide.md").write_text(
                "[web](https://example.com) [anchor](#section)\n",
                encoding="utf-8",
            )

            failures, relative_link_count = audit.audit_relative_links(root)

            self.assertEqual(failures, [])
            self.assertEqual(relative_link_count, 0)

    def test_anchor_link_is_resolved_to_heading(self) -> None:
        """验证页内锚点能解析到对应 Markdown 标题。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            docs.mkdir()
            (root / "README.md").write_text(
                "# Root\n\n## DuckDB 内存、溢写和 I/O 配置\n",
                encoding="utf-8",
            )
            (docs / "guide.md").write_text(
                "[io](../README.md#duckdb-内存溢写和-io-配置)\n"
                "[bad](../README.md#missing-heading)\n",
                encoding="utf-8",
            )

            failures, anchor_count = audit.audit_anchor_links(root)

            self.assertEqual(anchor_count, 2)
            self.assertEqual(len(failures), 1)
            self.assertIn("missing-heading", failures[0])

    def test_markdown_structure_requires_h1_and_docs_index(self) -> None:
        """验证 Markdown 必须有 H1，且 docs 索引合同存在。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            docs.mkdir()
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (root / "notes.md").write_text("No H1\n", encoding="utf-8")
            (docs / "README.md").write_text("# Docs\n", encoding="utf-8")
            (docs / "guide.md").write_text("# Guide\n", encoding="utf-8")

            failures = audit.audit_markdown_structure(root)

            self.assertTrue(any("notes.md" in item and "H1" in item for item in failures))
            self.assertTrue(any("guide.md" in item and "docs/README.md" in item for item in failures))

    def test_inline_source_paths_are_checked(self) -> None:
        """验证反引号中的仓库源码路径必须真实存在。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            src = root / "src"
            docs.mkdir()
            src.mkdir()
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (src / "worker.hpp").write_text("// worker\n", encoding="utf-8")
            (docs / "guide.md").write_text(
                "See `src/worker.hpp` and `src/missing.hpp`.\n",
                encoding="utf-8",
            )

            failures, path_count = audit.audit_inline_source_paths(root)

            self.assertEqual(path_count, 2)
            self.assertEqual(len(failures), 1)
            self.assertIn("src/missing.hpp", failures[0])

    def test_inline_glob_source_path_matches_recursive_files(self) -> None:
        """验证行内 glob 路径能递归匹配仓库源码文件。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            docs = root / "docs"
            headers = root / "src" / "protocol"
            docs.mkdir(parents=True)
            headers.mkdir(parents=True)
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (headers / "task_update.hpp").write_text("// protocol\n", encoding="utf-8")
            (docs / "guide.md").write_text("Use `src/*.hpp` contracts.\n", encoding="utf-8")

            failures, path_count = audit.audit_inline_source_paths(root)

            self.assertEqual(failures, [])
            self.assertEqual(path_count, 1)

    def test_escaping_workspace_evidence_link_is_reported_in_standalone_checkout(self) -> None:
        """验证独立仓检出中的工作区证据越界链接会被拒绝。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "xd-standalone"
            docs = root / "docs"
            docs.mkdir(parents=True)
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (docs / "guide.md").write_text(
                "[evidence](../../../test/detail/duckworker/r1/summary.md)\n",
                encoding="utf-8",
            )

            failures, relative_link_count = audit.audit_relative_links(root)

            self.assertEqual(relative_link_count, 1)
            self.assertEqual(len(failures), 1)
            self.assertIn("../../../test/detail/duckworker/r1/summary.md", failures[0])
            self.assertIn("escapes repository", failures[0])

    def test_existing_workspace_link_outside_repository_is_still_rejected(self) -> None:
        """验证即使目标存在，指向仓库外的工作区链接仍不符合合同。"""
        with tempfile.TemporaryDirectory() as temporary:
            workspace = Path(temporary)
            root = workspace / "code" / "duckdb-worker"
            docs = root / "docs"
            evidence = workspace / "test" / "detail" / "r1"
            docs.mkdir(parents=True)
            evidence.mkdir(parents=True)
            (root / "README.md").write_text("# Root\n", encoding="utf-8")
            (evidence / "summary.md").write_text("# Evidence\n", encoding="utf-8")
            (docs / "guide.md").write_text(
                "[evidence](../../../test/detail/r1/summary.md)\n",
                encoding="utf-8",
            )

            failures, relative_link_count = audit.audit_relative_links(root)

            self.assertEqual(relative_link_count, 1)
            self.assertEqual(len(failures), 1)
            self.assertIn("escapes repository", failures[0])

    def test_http_reason_contract_reports_missing_documentation(self) -> None:
        """验证源码新增 503 reason 后，API 文档缺少同名合同会被报告。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source_dir = root / "src" / "server"
            docs_dir = root / "docs"
            source_dir.mkdir(parents=True)
            docs_dir.mkdir(parents=True)
            (source_dir / "local_worker.cpp").write_text(
                '''
                static constexpr std::array names_{
                    "active_task_limit", "new_capacity_reason"
                };
                response.set_header("Retry-After", "1");
                body << R"({"task_http_503":{)";
                body << R"(},"task_http_413":{)";
                ''',
                encoding="utf-8",
            )
            (docs_dir / "api.md").write_text(
                "# API\n\n| reason |\n|---|\n| `active_task_limit` |\n",
                encoding="utf-8",
            )

            failures = audit.audit_http_reason_contracts(root)

            self.assertTrue(
                any("missing HTTP 503 reason new_capacity_reason" in item for item in failures)
            )

    def test_http_reason_contract_accepts_complete_source_and_docs(self) -> None:
        """验证源码 reason、Retry-After 和 metrics 合同齐全时审计通过。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source_dir = root / "src" / "server"
            docs_dir = root / "docs"
            source_dir.mkdir(parents=True)
            docs_dir.mkdir(parents=True)
            (source_dir / "local_worker.cpp").write_text(
                '''
                static constexpr std::array names_{"active_task_limit"};
                static constexpr std::array capacity_names_{"split_queue_capacity"};
                response.set_header("Retry-After", "1");
                body << R"({"task_http_503":{)";
                body << R"(},"task_http_413":{)";
                ''',
                encoding="utf-8",
            )
            (docs_dir / "api.md").write_text(
                "# API\n\n"
                "`active_task_limit`\n"
                "`split_queue_capacity`\n"
                "`Retry-After: 1`\n"
                "`task_http_503`\n"
                "`task_http_413`\n",
                encoding="utf-8",
            )

            self.assertEqual(audit.audit_http_reason_contracts(root), [])

    def test_wire_type_contract_reports_unclassified_label(self) -> None:
        """验证源码识别新的 @type 标签但分类文档遗漏时审计失败。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source_dir = root / "src" / "plan"
            docs_dir = root / "docs"
            source_dir.mkdir(parents=True)
            docs_dir.mkdir(parents=True)
            (source_dir / "parser.cpp").write_text(
                'const auto tag = string_field(node, "@type", "futureNode");\n',
                encoding="utf-8",
            )
            (docs_dir / "plan-categories.md").write_text("# 分类\n", encoding="utf-8")
            (docs_dir / "plan-parsing.md").write_text("# 解析\n", encoding="utf-8")
            (docs_dir / "api.md").write_text("# API\n", encoding="utf-8")

            failures, count = audit.audit_wire_type_contracts(root)

            self.assertEqual(count, 1)
            self.assertTrue(any("missing @type classification for futureNode" in item for item in failures))

    def test_wire_type_contract_accepts_documented_label(self) -> None:
        """验证所有源码标签都能在 canonical 文档中找到归属时审计通过。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source_dir = root / "src" / "plan"
            docs_dir = root / "docs"
            source_dir.mkdir(parents=True)
            docs_dir.mkdir(parents=True)
            (source_dir / "parser.cpp").write_text(
                'const auto tag = string_field(node, "@type", "tableScan");\n',
                encoding="utf-8",
            )
            (docs_dir / "plan-categories.md").write_text(
                "# 分类\n\n`tableScan` 已归属。\n",
                encoding="utf-8",
            )
            (docs_dir / "plan-parsing.md").write_text("# 解析\n", encoding="utf-8")
            (docs_dir / "api.md").write_text("# API\n", encoding="utf-8")

            failures, count = audit.audit_wire_type_contracts(root)

            self.assertEqual(count, 1)
            self.assertEqual(failures, [])

    def test_trino_type_contract_reports_missing_matrix_type(self) -> None:
        """验证类型映射新增基础类型但能力矩阵漏登记时审计失败。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            type_dir = root / "src" / "plan" / "type"
            docs_dir = root / "docs"
            type_dir.mkdir(parents=True)
            docs_dir.mkdir(parents=True)
            (type_dir / "mapping.cpp").write_text(
                '''
                if (type == "bigint") return {};
                if (type == "timestamp") return {};
                constexpr std::string_view prefix = "decimal(";
                ''',
                encoding="utf-8",
            )
            (docs_dir / "capability-matrix.md").write_text(
                "# Matrix\n\n`BIGINT` `DECIMAL(p,s)`\n",
                encoding="utf-8",
            )

            failures, count = audit.audit_trino_type_contracts(root)

            self.assertEqual(count, 3)
            self.assertTrue(any("missing capability matrix classification for Trino type timestamp" in item for item in failures))

    def test_trino_type_contract_accepts_complete_matrix(self) -> None:
        """验证基础类型、VARBINARY 和 DECIMAL 合同齐全时审计通过。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            type_dir = root / "src" / "plan" / "type"
            docs_dir = root / "docs"
            type_dir.mkdir(parents=True)
            docs_dir.mkdir(parents=True)
            (type_dir / "mapping.cpp").write_text(
                '''
                if (type == "bigint") return {};
                if (type == "varbinary") return {};
                constexpr std::string_view prefix = "decimal(";
                ''',
                encoding="utf-8",
            )
            (docs_dir / "capability-matrix.md").write_text(
                "# Matrix\n\n`BIGINT` `VARBINARY` `DECIMAL(p,s)`\n",
                encoding="utf-8",
            )

            failures, count = audit.audit_trino_type_contracts(root)

            self.assertEqual(count, 3)
            self.assertEqual(failures, [])

    def test_current_repository_contracts_pass(self) -> None:
        """验证当前仓库全部文档链接、路由和 SVG 合同通过。"""
        failures, relative_link_count = audit.audit_relative_links()
        self.assertEqual(failures, [])
        self.assertGreater(relative_link_count, 0)
        inline_failures, inline_path_count = audit.audit_inline_source_paths()
        self.assertEqual(inline_failures, [])
        self.assertGreater(inline_path_count, 0)
        self.assertEqual(audit.audit_api_routes(), [])
        self.assertEqual(audit.audit_external_client_contracts(), [])
        self.assertEqual(audit.audit_anchor_links()[0], [])
        self.assertEqual(audit.audit_markdown_structure(), [])
        plan_failures, plan_count = audit.audit_plan_symbol_contracts()
        self.assertEqual(plan_failures, [])
        expected_plan_count = sum(
            len(contract.doc_paths) for contract in audit.PLAN_SYMBOL_CONTRACTS
        )
        self.assertEqual(plan_count, expected_plan_count)
        function_failures, function_count = audit.audit_function_signature_contracts()
        self.assertEqual(function_failures, [])
        self.assertEqual(function_count, len(audit.FUNCTION_SIGNATURE_CONTRACTS))
        self.assertEqual(function_count, 27)
        window_contracts = [
            contract
            for contract in audit.FUNCTION_SIGNATURE_CONTRACTS
            if contract.source_path == "src/plan/node/window.cpp"
        ]
        self.assertEqual(
            [contract.function_id for contract in window_contracts],
            [
                "row_number():bigint",
                "rank():bigint",
                "dense_rank():bigint",
                "count<t>(t):bigint",
            ],
        )

    def test_function_signature_contract_reports_missing_document_id(self) -> None:
        """验证完整 functionId 未登记到签名文档时会报告漂移。"""
        contract = audit.FunctionSignatureContract(
            function_id="$example():bigint",
            source_path="src/plan/function/example.cpp",
            source_fragment='id == "$example():bigint"',
        )
        original_contracts = audit.FUNCTION_SIGNATURE_CONTRACTS
        audit.FUNCTION_SIGNATURE_CONTRACTS = (contract,)
        try:
            with tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                source = root / "src" / "plan" / "function"
                docs = root / "docs"
                source.mkdir(parents=True)
                docs.mkdir(parents=True)
                (source / "example.cpp").write_text(
                    'id == "$example():bigint"\n', encoding="utf-8"
                )
                (docs / "function-signatures.md").write_text("# 签名\n", encoding="utf-8")

                failures, count = audit.audit_function_signature_contracts(root)

                self.assertEqual(count, 1)
                self.assertEqual(len(failures), 1)
                self.assertIn("$example():bigint", failures[0])
                self.assertIn("missing from docs/function-signatures.md", failures[0])
        finally:
            audit.FUNCTION_SIGNATURE_CONTRACTS = original_contracts

    def test_function_signature_contract_reports_missing_source_anchor(self) -> None:
        """验证源码锚点被重命名或拆行漂移时会报告失败。"""
        contract = audit.FunctionSignatureContract(
            function_id="$example():bigint",
            source_path="src/plan/function/example.cpp",
            source_fragment='id == "$example():bigint"',
        )
        original_contracts = audit.FUNCTION_SIGNATURE_CONTRACTS
        audit.FUNCTION_SIGNATURE_CONTRACTS = (contract,)
        try:
            with tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                source = root / "src" / "plan" / "function"
                docs = root / "docs"
                source.mkdir(parents=True)
                docs.mkdir(parents=True)
                (source / "example.cpp").write_text(
                    'id == "$renamed():bigint"\n', encoding="utf-8"
                )
                (docs / "function-signatures.md").write_text(
                    "# 签名\n\n`$example():bigint`\n", encoding="utf-8"
                )

                failures, count = audit.audit_function_signature_contracts(root)

                self.assertEqual(count, 1)
                self.assertEqual(len(failures), 1)
                self.assertIn("source anchor missing", failures[0])
                self.assertIn("src/plan/function/example.cpp", failures[0])
        finally:
            audit.FUNCTION_SIGNATURE_CONTRACTS = original_contracts

    def test_svg_contract_accepts_accessible_self_contained_diagram(self) -> None:
        """验证包含元数据和足够主题色的自包含 SVG 被接受。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            assets = root / "docs" / "assets"
            assets.mkdir(parents=True)
            (assets / "diagram.svg").write_text(
                '''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">
  <title>测试图</title><desc>说明</desc>
  <rect fill="#1f5f99"/><rect fill="#2a9d8f"/><rect fill="#7b61b3"/>
  <rect fill="#d9822b"/><rect fill="#9b3030"/>
</svg>''',
                encoding="utf-8",
            )

            failures, svg_count = audit.audit_svg_contracts(root)

            self.assertEqual(svg_count, 1)
            self.assertEqual(failures, [])

    def test_svg_contract_rejects_missing_metadata_and_active_content(self) -> None:
        """验证缺少标题描述或包含外链内容的 SVG 被拒绝。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            assets = root / "docs" / "assets"
            assets.mkdir(parents=True)
            (assets / "bad.svg").write_text(
                '''<svg viewBox="0 0 100 100" onload="alert(1)">
  <script>alert(1)</script>
  <rect fill="#1f5f99"/>
</svg>''',
                encoding="utf-8",
            )

            failures, svg_count = audit.audit_svg_contracts(root)

            self.assertEqual(svg_count, 1)
            self.assertTrue(any("missing <title>" in item for item in failures))
            self.assertTrue(any("missing <desc>" in item for item in failures))
            self.assertTrue(any("theme colors" in item for item in failures))
            self.assertTrue(any("active or external SVG content" in item for item in failures))

    def test_plan_symbol_contract_accepts_matching_source_and_docs(self) -> None:
        """验证计划符号合同能接受源码定义和两份文档引用都存在的仓库。"""
        contract = audit.PlanSymbolContract(
            symbol="example_plan_binding",
            source_path="src/plan/example.cpp",
            source_fragment="void example_plan_binding(",
            doc_paths=("docs/plan-parsing.md", "docs/plan-categories.md"),
        )
        original_contracts = audit.PLAN_SYMBOL_CONTRACTS
        audit.PLAN_SYMBOL_CONTRACTS = (contract,)
        try:
            with tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                source = root / "src" / "plan"
                docs = root / "docs"
                source.mkdir(parents=True)
                docs.mkdir(parents=True)
                (source / "example.cpp").write_text(
                    "void example_plan_binding() {}\n", encoding="utf-8"
                )
                (docs / "plan-parsing.md").write_text(
                    "# Plan\n\n`example_plan_binding()`\n", encoding="utf-8"
                )
                (docs / "plan-categories.md").write_text(
                    "# Categories\n\n`example_plan_binding()`\n", encoding="utf-8"
                )

                failures, checked_count = audit.audit_plan_symbol_contracts(root)

                self.assertEqual(failures, [])
                self.assertEqual(checked_count, 2)
        finally:
            audit.PLAN_SYMBOL_CONTRACTS = original_contracts

    def test_plan_symbol_contract_reports_drift_and_missing_source(self) -> None:
        """验证源码片段缺失或文档不再引用符号时会报告漂移。"""
        contract = audit.PlanSymbolContract(
            symbol="example_plan_binding",
            source_path="src/plan/example.cpp",
            source_fragment="void renamed_example_binding(",
            doc_paths=("docs/plan-parsing.md",),
        )
        original_contracts = audit.PLAN_SYMBOL_CONTRACTS
        audit.PLAN_SYMBOL_CONTRACTS = (contract,)
        try:
            with tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                source = root / "src" / "plan"
                docs = root / "docs"
                source.mkdir(parents=True)
                docs.mkdir(parents=True)
                (source / "example.cpp").write_text(
                    "void example_plan_binding() {}\n", encoding="utf-8"
                )
                (docs / "plan-parsing.md").write_text("# Plan\n\n无关说明\n", encoding="utf-8")

                failures, checked_count = audit.audit_plan_symbol_contracts(root)

                self.assertEqual(checked_count, 1)
                self.assertEqual(len(failures), 2)
                self.assertTrue(any("source definition fragment not found" in item for item in failures))
                self.assertTrue(any("missing reference in docs/plan-parsing.md" in item for item in failures))
        finally:
            audit.PLAN_SYMBOL_CONTRACTS = original_contracts


if __name__ == "__main__":
    unittest.main()
