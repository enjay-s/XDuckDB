#!/usr/bin/env python3
"""用动态合成样本验证源码隐私门禁、索引身份和诊断脱敏边界。"""

from __future__ import annotations

import contextlib
import io
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import source_privacy_audit as audit


class SourcePrivacyAuditTest(unittest.TestCase):
    """覆盖高置信规则、非文本载荷、Git 输入和不泄露原文的失败输出。"""

    def test_detects_each_supported_rule(self) -> None:
        """动态构造形态样本，避免把完整令牌或个人路径写入测试源码。"""
        samples = {
            "private_key": b"-----BEGIN " + b"OPENSSH PRIVATE KEY-----",
            "aws_access_key": b"AK" + b"IA" + b"A" * 16,
            "github_token": b"gh" + b"p_" + b"a" * 36,
            "github_fine_grained_token": b"github_" + b"pat_" + b"a" * 82,
            "slack_token": b"xo" + b"xb-" + b"1234567890-" + b"a" * 24,
            "credential_url": b"https://" + b"example-user:example-pass@" + b"example.invalid",
            "home_path": b"/" + b"home/" + b"fixture-user/project",
            "windows_home_path": b"C:" + b"\\Users\\" + b"fixture-user\\project",
        }
        for rule, value in samples.items():
            for encoding in ["ascii", "utf-16le", "utf-16be", "utf-32le", "utf-32be"]:
                with self.subTest(rule=rule, encoding=encoding):
                    content = ("first line\n" + value.decode()).encode(encoding)
                    self.assertEqual(audit.scan_bytes("sample.txt", content), [
                        {"path": "sample.txt", "line": 2, "rule": rule},
                    ])

    def test_clean_placeholders_and_public_urls(self) -> None:
        """环境变量、占位说明和不含 userinfo 的公开地址保持合法。"""
        self.assertEqual(audit.scan_bytes(
            "README.md",
            b"${ACCESS_TOKEN} https://example.invalid /path/to/worker "
            b"/usr/local/lib https://user@example.invalid [REDACTED_SECRET]",
        ), [])

    def test_binary_and_utf16_payloads_are_not_skipped(self) -> None:
        """非文本文件或 NUL 编码不能绕过可见秘密形态检查。"""
        value = "gh" + "p_" + "a" * 36
        for content in [b"\x00\xff" + value.encode(), value.encode("utf-16le")]:
            with self.subTest(size=len(content)):
                self.assertTrue(audit.scan_bytes("data.bin", content))

    def test_nul_delimited_binary_preserves_token_boundaries(self) -> None:
        """NUL 分隔的二进制令牌不得因相邻字母数字被拼接而漏报。"""
        key = b"AK" + b"IA" + b"A" * 16
        content = b"first line\nprefix\0" + key + b"\0suffix"
        findings = audit.scan_bytes("fixture.bin", content)
        self.assertEqual(findings, [{"path": "fixture.bin", "line": 2, "rule": "aws_access_key"}])
        self.assertNotIn(key.decode(), json.dumps(findings))

    def test_utf_nul_boundaries_and_line_numbers(self) -> None:
        """UTF-16/32 大小端保留真实 NUL、换行和独立命中计数。"""
        key = "AK" + "IA" + "A" * 16
        for encoding in ["utf-16le", "utf-16be", "utf-32le", "utf-32be"]:
            for prefix in ["", "前言\nprefix\0"]:
                with self.subTest(encoding=encoding, prefix=bool(prefix)):
                    content = (prefix + key + "\0suffix\n" + key).encode(encoding)
                    line = 2 if prefix else 1
                    self.assertEqual(audit.scan_bytes("fixture.bin", content), [
                        {"path": "fixture.bin", "line": line, "rule": "aws_access_key"},
                        {"path": "fixture.bin", "line": line + 1, "rule": "aws_access_key"},
                    ])

    def test_nul_inside_token_is_not_deleted(self) -> None:
        """真实 NUL 不能被移除后制造一个原本不存在的连续令牌。"""
        fragment = "AK" + "IA" + "A" * 8 + "\0" + "A" * 8
        for encoding in ["ascii", "utf-16le", "utf-16be", "utf-32le", "utf-32be"]:
            with self.subTest(encoding=encoding):
                self.assertEqual(audit.scan_bytes("fixture.bin", fragment.encode(encoding)), [])

    def test_utf_bom_and_malformed_suffix_preserve_visible_token(self) -> None:
        """BOM 和末尾损坏不能跳过同一文件中完整、可解码的令牌。"""
        key = "AK" + "IA" + "A" * 16
        encodings = {
            "utf-16le": b"\xff\xfe",
            "utf-16be": b"\xfe\xff",
            "utf-32le": b"\xff\xfe\0\0",
            "utf-32be": b"\0\0\xfe\xff",
        }
        for encoding, bom in encodings.items():
            with self.subTest(encoding=encoding):
                content = bom + ("first\n" + key + "\0suffix").encode(encoding) + b"\xff"
                self.assertEqual(audit.scan_bytes("fixture.bin", content), [
                    {"path": "fixture.bin", "line": 2, "rule": "aws_access_key"},
                ])

    def test_invalid_utf_sequence_is_not_deleted_between_fragments(self) -> None:
        """替代非法码点时保留边界，不能忽略损坏字节后拼成一个令牌。"""
        for encoding in ["utf-16le", "utf-16be", "utf-32le", "utf-32be"]:
            with self.subTest(encoding=encoding):
                content = ("AK" + "IA" + "A" * 8 + "\ud800" + "A" * 8).encode(
                    encoding, errors="surrogatepass"
                )
                self.assertEqual(audit.scan_bytes("fixture.bin", content), [])

    def test_utf_findings_remain_bounded_without_duplicate_counts(self) -> None:
        """宽字符多行密集命中保留精确数量，诊断明细仍受统一上限约束。"""
        key = "AK" + "IA" + "A" * 16
        for encoding in ["utf-16le", "utf-16be", "utf-32le", "utf-32be"]:
            with self.subTest(encoding=encoding), \
                 mock.patch.object(audit, "index_entries", return_value=[("100644", "a" * 40, "f")]), \
                 mock.patch.object(audit, "read_index_blob", return_value=(
                     ("prefix\0" + key + "\0suffix\n") * (audit.MAX_FINDINGS + 3)
                 ).encode(encoding)):
                result = audit.audit_repository(Path("."), False)
            self.assertEqual(result["finding_count"], audit.MAX_FINDINGS + 3)
            self.assertEqual(len(result["findings"]), audit.MAX_FINDINGS)
            self.assertEqual(result["gate"], "FAIL")

    def test_diagnostics_redact_matching_file_names_and_values(self) -> None:
        """文件名也可能含敏感形态，输出不能复制命中值或控制字符。"""
        token = "gh" + "p_" + "b" * 36
        findings = audit.scan_bytes(token + "\n.txt", token.encode())
        text = json.dumps(findings)
        self.assertNotIn(token, text)
        self.assertIn("[REDACTED]", text)
        self.assertEqual(findings[0]["rule"], "github_token")

    def test_all_findings_are_counted_but_output_is_bounded(self) -> None:
        """大量命中只保留有界明细，同时总数和失败结论不能被截断掩盖。"""
        secret = b"AK" + b"IA" + b"C" * 16
        data = (secret + b"\n") * (audit.MAX_FINDINGS + 3)
        with mock.patch.object(audit, "index_entries", return_value=[("100644", "a" * 40, "f")]), \
             mock.patch.object(audit, "read_index_blob", return_value=data):
            result = audit.audit_repository(Path("."), worktree=False)
        self.assertEqual(result["finding_count"], audit.MAX_FINDINGS + 3)
        self.assertEqual(len(result["findings"]), audit.MAX_FINDINGS)
        self.assertEqual(result["gate"], "FAIL")

    def test_parses_nul_delimited_index_and_rejects_conflicts(self) -> None:
        """文件名中的空格和换行不能拆坏索引；未解决的 merge stage 必须失败。"""
        output = b"100644 " + b"a" * 40 + b" 0\tname with\nspace.txt\0"
        with mock.patch.object(audit, "git_bytes", side_effect=[b"", output]):
            self.assertEqual(audit.index_entries(Path("."))[0][2], "name with\nspace.txt")
        with mock.patch.object(audit, "git_bytes", side_effect=[b"", output.replace(b" 0\t", b" 2\t")]):
            with self.assertRaises(audit.AuditError):
                audit.index_entries(Path("."))

    def test_subdirectory_cannot_silently_reduce_scan_scope(self) -> None:
        """从子目录启动会截断 Git 路径集合，必须拒绝并要求仓库根目录。"""
        with mock.patch.object(audit, "git_bytes", return_value=b"tests/"):
            with self.assertRaisesRegex(audit.AuditError, "not_repository_root"):
                audit.index_entries(Path("."))

    def test_only_gitlinks_are_excluded(self) -> None:
        """第三方子模块仅计为范围排除，普通 third_party blob 仍必须检查。"""
        entries = [
            ("160000", "a" * 40, "third_party/module"),
            ("100644", "b" * 40, "third_party/copied.txt"),
        ]
        with mock.patch.object(audit, "index_entries", return_value=entries), \
             mock.patch.object(audit, "read_index_blob", return_value=b"clean") as read:
            result = audit.audit_repository(Path("."), worktree=False)
        self.assertEqual(read.call_count, 1)
        self.assertEqual(result["excluded_gitlinks"], 1)
        self.assertEqual(result["files_scanned"], 1)

    def test_index_mode_scans_blob_not_unstaged_worktree(self) -> None:
        """默认检查待提交 blob；本地未暂存的干净覆盖不能隐藏索引中的秘密。"""
        secret = b"gh" + b"p_" + b"d" * 36
        with mock.patch.object(audit, "index_entries", return_value=[("100644", "a" * 40, "f")]), \
             mock.patch.object(audit, "read_index_blob", return_value=secret), \
             mock.patch.object(audit, "read_worktree_file", side_effect=AssertionError("unexpected")):
            result = audit.audit_repository(Path("."), worktree=False)
        self.assertEqual(result["gate"], "FAIL")
        self.assertEqual(result["source"], "index")

    def test_submodule_name_is_scanned_without_reading_submodule(self) -> None:
        """子模块内容排除不允许目录名里的凭据绕过当前仓库门禁。"""
        token = "gh" + "p_" + "q" * 36
        entries = [("160000", "a" * 40, token), ("100644", "b" * 40, "file")]
        with mock.patch.object(audit, "index_entries", return_value=entries), \
             mock.patch.object(audit, "read_index_blob", return_value=b"clean") as read:
            result = audit.audit_repository(Path("."), False)
        self.assertEqual(read.call_count, 1)
        self.assertEqual(result["finding_count"], 1)
        self.assertEqual(result["gate"], "FAIL")

    def test_worktree_mode_includes_untracked(self) -> None:
        """预暂存检查包含未被忽略的新文件，避免新扫描器和测试漏扫。"""
        with mock.patch.object(audit, "index_entries", return_value=[("100644", "a" * 40, "old")]), \
             mock.patch.object(audit, "untracked_paths", return_value=["new"]), \
             mock.patch.object(audit, "read_worktree_file", return_value=b"clean") as read:
            result = audit.audit_repository(Path("."), worktree=True)
        self.assertEqual(read.call_count, 2)
        self.assertEqual(result["files_scanned"], 2)
        self.assertEqual(result["gate"], "PASS_LIMITED_SCOPE")

    def test_symlink_target_scanned_without_following(self) -> None:
        """只读链接目标文字，既不读取外部秘密，也不静默放过个人路径。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            link = root / "link"
            target = "/" + "home/" + "fixture-user/nonexistent"
            link.symlink_to(target)
            content = audit.read_worktree_file(root, "link")
            self.assertEqual(content, target.encode())
            self.assertTrue(audit.scan_bytes("link", content))

    def test_parent_symlink_and_traversal_are_rejected(self) -> None:
        """即使文件名来自异常输入，也不能越过仓库根读取任意本机文件。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "link").symlink_to(root, target_is_directory=True)
            for name in ["../outside", "/absolute", "link/file"]:
                with self.subTest(name=name), self.assertRaises(audit.AuditError):
                    audit.read_worktree_file(root, name)

    def test_oversized_index_blob_is_rejected_before_content_read(self) -> None:
        """超出资源上限时必须阻断而非跳过，也不能先加载完整大文件。"""
        with mock.patch.object(audit, "git_bytes", return_value=str(audit.MAX_FILE_BYTES + 1).encode()) as git:
            with self.assertRaises(audit.AuditError):
                audit.read_index_blob(Path("."), "a" * 40)
        self.assertEqual(git.call_count, 1)

    def test_total_budget_stops_reading_and_fails(self) -> None:
        """达到累计预算后停止读取，不能把未扫描的余下文件解释成通过。"""
        entries = [("100644", "a" * 40, "first"), ("100644", "b" * 40, "next")]
        with mock.patch.object(audit, "MAX_TOTAL_BYTES", 3), \
             mock.patch.object(audit, "index_entries", return_value=entries), \
             mock.patch.object(audit, "read_index_blob", return_value=b"four") as read:
            result = audit.audit_repository(Path("."), False)
        self.assertEqual(result["gate"], "FAIL")
        self.assertEqual(read.call_count, 1)
        self.assertEqual(result["error_count"], 1)

    def test_worktree_regular_file_and_fifo(self) -> None:
        """普通文件完整读取；特殊文件不能阻塞扫描线程或冒充空白内容。"""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "file").write_bytes(b"contents")
            self.assertEqual(audit.read_worktree_file(root, "file"), b"contents")
            audit.os.mkfifo(root / "pipe")
            with self.assertRaisesRegex(audit.AuditError, "not_regular_file"):
                audit.read_worktree_file(root, "pipe")

    def test_sensitive_path_is_a_finding_even_with_clean_content(self) -> None:
        """文件名内的令牌本身也必须阻断，不能只清理诊断显示后放过。"""
        token = "gh" + "p_" + "x" * 36
        with mock.patch.object(audit, "index_entries", return_value=[("100644", "a" * 40, token)]), \
             mock.patch.object(audit, "read_index_blob", return_value=b"clean"):
            result = audit.audit_repository(Path("."), False)
        self.assertEqual(result["finding_count"], 1)
        self.assertEqual(result["findings"][0]["location"], "path")
        self.assertNotIn(token, json.dumps(result))

    def test_read_error_fails_closed_and_redacts_exception(self) -> None:
        """读取失败返回安全错误类别，不把异常中的本机路径或原文打印到 CI。"""
        with mock.patch.object(audit, "index_entries", return_value=[("100644", "a" * 40, "f")]), \
             mock.patch.object(audit, "read_index_blob", side_effect=OSError("sensitive diagnostic")):
            result = audit.audit_repository(Path("."), worktree=False)
        self.assertEqual(result["gate"], "FAIL")
        self.assertEqual(result["error_count"], 1)
        self.assertNotIn("sensitive diagnostic", json.dumps(result))

    def test_empty_scope_does_not_pass(self) -> None:
        """空索引不能制造无隐私源码的绿色结果。"""
        with mock.patch.object(audit, "index_entries", return_value=[]):
            self.assertEqual(audit.audit_repository(Path("."), False)["gate"], "FAIL")

    def test_cli_git_failure_has_nonzero_exit_without_raw_stderr(self) -> None:
        """Git 失败只输出安全分类，不复制命令参数或底层 stderr。"""
        out = io.StringIO()
        with mock.patch.object(audit, "index_entries", side_effect=audit.AuditError("git_failure")), \
             contextlib.redirect_stdout(out):
            code = audit.main([])
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(out.getvalue())["gate"], "FAIL")

    def test_git_wrapper_does_not_reemit_subprocess_diagnostics(self) -> None:
        """底层 Git 命令的异常文本和环境信息始终留在调用边界内。"""
        error = subprocess.CalledProcessError(128, ["git"], stderr=b"private value")
        with mock.patch.object(audit.subprocess, "run", side_effect=error):
            with self.assertRaisesRegex(audit.AuditError, "^git_failure$"):
                audit.git_bytes(Path("."), ["ls-files"])


if __name__ == "__main__":
    unittest.main()
