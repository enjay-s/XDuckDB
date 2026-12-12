#!/usr/bin/env python3
"""Focused tests for conservative header prototype contract auditing."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import header_contract_audit as audit


class HeaderContractAuditTest(unittest.TestCase):
    """固定 C++ 原型扫描、风险识别和 RAII 合同覆盖规则。"""
    def write_header(self, root: Path, relative: str, text: str) -> Path:
        """在临时仓库写入头文件和可选合同注释，供审计器扫描。"""
        path = root / "src" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def test_direct_contract_passes(self) -> None:
        """验证高风险原型紧邻合同注释时审计通过。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write_header(
                root,
                "service.hpp",
                """#pragma once
namespace demo {
class Service {
public:
    // 接管响应体所有权；网络等待期间释放锁。
    void fetch(std::string body);
};
}
""",
            )
            failures, declarations, risk, documented = audit.audit_headers(root)
            self.assertEqual(failures, [])
            self.assertEqual(declarations, 1)
            self.assertEqual(risk, 1)
            self.assertEqual(documented, 1)

    def test_inline_local_variable_and_control_statement_are_not_prototypes(self) -> None:
        """验证函数体内局部变量和控制语句不会被误报为原型。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write_header(
                root,
                "chunk.hpp",
                """#pragma once
namespace demo {
inline void read(duckdb_data_chunk chunk) {
    protocol::Page page(3);
    for (auto row = 0; row < 3; ++row) {
        if (validity && !validity_row_is_valid(validity, row)) {
            column.emplace_back(std::nullopt);
        }
    }
}
}
""",
            )
            failures, declarations, _, _ = audit.audit_headers(root)
            self.assertEqual(declarations, 0)
            self.assertEqual(failures, [])

    def test_missing_risk_contract_is_reported_with_line(self) -> None:
        """验证缺少风险合同的原型会带行号报告。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write_header(
                root,
                "client.hpp",
                """#pragma once
namespace demo {
class Client {
public:
    bool fetch_remote(std::string_view token);
};
}
""",
            )
            failures, _, risk, documented = audit.audit_headers(root)
            self.assertEqual(risk, 1)
            self.assertEqual(documented, 0)
            self.assertEqual(len(failures), 1)
            self.assertIn("client.hpp:5", failures[0])
            self.assertIn("fetch_remote", failures[0])

    def test_semicolon_and_brace_in_string_do_not_change_scope(self) -> None:
        """验证字符串中的分号和花括号不会干扰作用域解析。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write_header(
                root,
                "scope.hpp",
                """#pragma once
namespace demo {
const char* message = "if (x) { return; };";
class Client {
public:
    // 读取 token 并持有响应体所有权。
    bool fetch_remote(std::string_view token);
};
}
""",
            )
            failures, declarations, risk, documented = audit.audit_headers(root)
            self.assertEqual(failures, [])
            self.assertEqual(risk, 1)
            self.assertEqual(documented, 1)

    def test_type_level_raii_contract_covers_destructor(self) -> None:
        """验证类型级所有权合同可以覆盖析构函数等特殊成员。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            self.write_header(
                root,
                "chunk.hpp",
                """#pragma once
namespace demo {
// RAII 包装 DuckDB C API 句柄，析构释放句柄。
struct Chunk {
    ~Chunk();
};
}
""",
            )
            failures, _, _, documented = audit.audit_headers(root)
            self.assertEqual(failures, [])
            self.assertEqual(documented, 1)

    def test_current_repository_headers_pass(self) -> None:
        """验证当前仓库全部高风险头文件原型均有合同覆盖。"""
        failures, declarations, risk, documented = audit.audit_headers()
        self.assertEqual(failures, [])
        self.assertGreaterEqual(declarations, 250)
        self.assertGreaterEqual(risk, 180)
        self.assertEqual(risk, documented)

    def test_cli_accepts_repository_root(self) -> None:
        """验证 CLI 接受仓库根目录并正确定位 src 头文件。"""
        result = audit.main(["--repo-root", str(audit.REPO_ROOT)])
        self.assertEqual(result, 0)


if __name__ == "__main__":
    unittest.main()
