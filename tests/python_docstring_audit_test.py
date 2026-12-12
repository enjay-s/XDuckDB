#!/usr/bin/env python3
"""Python 文档字符串合同审计器的聚焦单元测试。"""

from __future__ import annotations

import ast
import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import python_docstring_audit as audit


class PythonDocstringAuditTest(unittest.TestCase):
    """验证审计器能识别有效说明和无意义占位文本。"""

    def test_meaningful_docstring_passes(self) -> None:
        """包含职责和副作用的文档字符串应通过。"""
        tree = ast.parse(
            'def run():\n    """启动测试 Worker，并在退出时回收进程。"""\n'
        )
        self.assertTrue(audit.has_meaningful_docstring(tree.body[0]))

    def test_audit_reports_missing_module_class_and_function(self) -> None:
        """缺少模块、类或函数说明时应给出可定位失败。"""
        source = '''"""模块说明足够长。"""

class Example:
    def helper(self):
        return 1

def documented():
    """执行一个具有明确副作用的聚焦验证。"""
    return 2
'''
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            package = root / "tests"
            package.mkdir()
            (package / "example.py").write_text(source, encoding="utf-8")
            failures = audit.audit_repository(root)
            names = {(item.kind, item.name) for item in failures}
            self.assertIn(("class", "Example"), names)
            self.assertIn(("method", "helper"), names)
            self.assertNotIn(("function", "documented"), names)

    def test_short_or_identical_docstring_is_not_meaningful(self) -> None:
        """复述函数名或过短文本不能满足企业级合同。"""
        tree = ast.parse("def helper():\n    \"\"\"helper\"\"\"\n")
        function = tree.body[0]
        self.assertFalse(audit.has_meaningful_docstring(function))

    def test_nested_helper_and_template_docstring_are_audited(self) -> None:
        """嵌套 helper 必须有具体说明，模板句即使存在也不能通过。"""
        source = '''"""模块说明足够长。"""

class Example:
    def outer(self):
        def helper():
            """实现 helper 辅助逻辑，明确输入、输出和资源副作用。"""
            return 1
        return helper
'''
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "tests").mkdir()
            path = root / "tests" / "example.py"
            path.write_text(source, encoding="utf-8")
            failures = audit.audit_repository(root)
            helper_failures = [
                item for item in failures if item.name == "helper"
            ]
            self.assertEqual([(item.lineno, item.kind) for item in helper_failures], [(5, "function")])


if __name__ == "__main__":
    unittest.main()
