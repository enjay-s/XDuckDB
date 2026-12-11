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
    def test_route_contracts_are_unique_and_nonempty(self) -> None:
        keys = [(item.method, item.path) for item in audit.ROUTE_CONTRACTS]
        self.assertGreaterEqual(len(keys), 10)
        self.assertEqual(len(keys), len(set(keys)))

    def test_doc_path_conversion(self) -> None:
        self.assertEqual(
            audit.route_template_to_doc_path("/v1/task/:task/results/:buffer/:token"),
            "/v1/task/{task}/results/{buffer}/{token}",
        )

    def test_missing_relative_link_is_reported(self) -> None:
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

    def test_current_repository_contracts_pass(self) -> None:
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

    def test_svg_contract_accepts_accessible_self_contained_diagram(self) -> None:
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


if __name__ == "__main__":
    unittest.main()
