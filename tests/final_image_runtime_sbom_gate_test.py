#!/usr/bin/env python3
"""运行文件 SBOM 身份门禁和 workflow 接线测试。"""

from __future__ import annotations

import importlib.util
import io
import json
import os
import stat
import subprocess
import sys
import tempfile
import types
import unittest
from contextlib import ExitStack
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


class ReadProbe:
    """记录真实读取请求和累计字节，兼容旧Path入口与新描述符入口。"""

    def __init__(self, raw: bytes, reported_size: int | None = None) -> None:
        """固定小型输入与stat快照，不创建巨型文件。"""
        self.raw = raw
        self.requests: list[int] = []
        self.bytes_read = 0
        self.closed = False
        self.before = types.SimpleNamespace(
            st_mode=stat.S_IFREG | 0o600,
            st_size=len(raw) if reported_size is None else reported_size,
            st_dev=1, st_ino=2, st_mtime_ns=3, st_ctime_ns=4,
        )
        self.after = types.SimpleNamespace(**vars(self.before))

    def stream(self, *args, **kwargs):
        """同时模拟两个IO入口，但不替消费方添加读取上限。"""
        probe = self

        class Stream(io.BytesIO):
            """保持read默认整读语义，逐次记录实际消费。"""

            def read(self, size=-1):
                """缺少显式预算时如实记录负数，不默默截断输入。"""
                probe.requests.append(size)
                raw = super().read(size)
                probe.bytes_read += len(raw)
                return raw

            def fileno(self):
                """提供固定合成描述符，只能交给已mock的fstat。"""
                return 91

            def close(self):
                """记录上下文退出时是否释放流。"""
                probe.closed = True
                return super().close()

        return Stream(self.raw)

    def read_bytes(self):
        """旧实现的整读保持无界调用，确保同一测试在旧代码失败。"""
        with self.stream() as stream:
            return stream.read()

    def install(self, stack: ExitStack) -> None:
        """冻结IO与文件元数据，产品解析和CLI输出保持真实执行。"""
        stack.enter_context(mock.patch.object(Path, "is_symlink", return_value=False))
        stack.enter_context(mock.patch.object(Path, "is_file", return_value=True))
        stack.enter_context(mock.patch.object(Path, "stat", return_value=self.before))
        stack.enter_context(mock.patch.object(Path, "read_bytes", side_effect=self.read_bytes))
        stack.enter_context(mock.patch.object(Path, "open", side_effect=self.stream))
        stack.enter_context(mock.patch.object(os, "open", return_value=91))
        stack.enter_context(mock.patch.object(os, "fdopen", side_effect=self.stream))
        stack.enter_context(mock.patch.object(
            os, "fstat", side_effect=[self.before, self.after]))
        stack.enter_context(mock.patch.object(
            os, "close", side_effect=lambda _descriptor: setattr(self, "closed", True)))


class RuntimeReadBudgetTest(unittest.TestCase):
    """用同一IO观测器验证旧实现失败和候选修复通过。"""

    def assert_bounded(self, probe: ReadProbe, limit: int) -> None:
        """请求长度与累计读取量必须同时受限，不能读完再检查。"""
        self.assertTrue(probe.requests)
        self.assertTrue(all(type(size) is int and 0 < size <= limit + 1
                            for size in probe.requests))
        self.assertLessEqual(probe.bytes_read, limit + 1)
        self.assertTrue(probe.closed)

    def test_small_json_read_has_explicit_budget(self) -> None:
        """合法小文件也必须显式限制read长度。"""
        probe = ReadProbe(b'{"fixture": true}')
        with ExitStack() as stack:
            probe.install(stack)
            self.assertEqual(GATE.read_limited_json(Path("fixture.json"), 64),
                             {"fixture": True})
        self.assert_bounded(probe, 64)

    def test_json_growth_after_stat_is_bounded(self) -> None:
        """stat后增长只能读预算加一字节，必须拒绝增长输入。"""
        probe = ReadProbe(b" " * 130, reported_size=1)
        with ExitStack() as stack:
            probe.install(stack)
            with self.assertRaises(GATE.GateError):
                GATE.read_limited_json(Path("fixture.json"), 64)
        self.assert_bounded(probe, 64)

    def test_fingerprint_cli_read_has_explicit_budget(self) -> None:
        """真实CLI的有效指纹读取必须在读取入口落实64KiB预算。"""
        raw = (fingerprint("bin/xduckdb-local-worker", "a" * 64)
               + fingerprint("lib/libduckdb.so", "b" * 64)
               + fingerprint("lib/httpfs.duckdb_extension", "c" * 64)).encode()
        probe = ReadProbe(raw)
        output = io.StringIO()
        with ExitStack() as stack:
            probe.install(stack)
            stack.enter_context(mock.patch.object(
                GATE, "read_limited_json", return_value=spdx_document()))
            stack.enter_context(mock.patch.object(
                sys, "argv", ["gate", "--spdx", "fixture.json",
                              "--fingerprints", "fixture.txt"]))
            stack.enter_context(mock.patch.object(sys, "stdout", output))
            self.assertEqual(GATE.main(), 0)
        self.assertEqual(json.loads(output.getvalue())["gate"], "PASS_RUNTIME_SBOM_IDENTITY")
        self.assert_bounded(probe, GATE.MAX_FINGERPRINT_BYTES)

    def test_exact_budget_and_extra_byte(self) -> None:
        """恰好等于预算可读取，多一字节即拒绝，不能静默截断。"""
        probe = ReadProbe(b"x" * 64)
        with ExitStack() as stack:
            probe.install(stack)
            self.assertEqual(GATE.read_limited_bytes(Path("fixture"), 64), b"x" * 64)
        self.assert_bounded(probe, 64)
        growing = ReadProbe(b"x" * 65, reported_size=64)
        with ExitStack() as stack:
            growing.install(stack)
            with self.assertRaisesRegex(GATE.GateError, "^input_budget_exceeded$"):
                GATE.read_limited_bytes(Path("fixture"), 64)
        self.assert_bounded(growing, 64)

    def test_stat_budget_rejected_without_read(self) -> None:
        """fstat已超限时不读取正文，仍释放已打开描述符。"""
        probe = ReadProbe(b"{}", reported_size=65)
        with ExitStack() as stack:
            probe.install(stack)
            with self.assertRaisesRegex(GATE.GateError, "^input_budget_exceeded$"):
                GATE.read_limited_json(Path("fixture"), 64)
        self.assertEqual(probe.requests, [])
        self.assertEqual(probe.bytes_read, 0)
        self.assertTrue(probe.closed)

    def test_metadata_drift_rejected(self) -> None:
        """同描述符的大小、时间戳和文件身份任一漂移都拒绝。"""
        for field in ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns"):
            with self.subTest(field=field):
                probe = ReadProbe(b"{}")
                setattr(probe.after, field, getattr(probe.before, field) + 1)
                with ExitStack() as stack:
                    probe.install(stack)
                    with self.assertRaisesRegex(
                        GATE.GateError, "^input_changed_during_read$"
                    ):
                        GATE.read_limited_json(Path("fixture"), 64)
                self.assert_bounded(probe, 64)

    def test_short_read_rejected(self) -> None:
        """读取结果短于打开时大小不能作为完整证据解析。"""
        probe = ReadProbe(b"{}", reported_size=5)
        with ExitStack() as stack:
            probe.install(stack)
            with self.assertRaisesRegex(GATE.GateError, "^input_changed_during_read$"):
                GATE.read_limited_json(Path("fixture"), 64)
        self.assert_bounded(probe, 64)

    def test_invalid_budget_does_not_open(self) -> None:
        """非法预算在打开输入前拒绝，bool不能伪装整数。"""
        with mock.patch.object(os, "open") as opened:
            for limit in (0, -1, True, 1.5):
                with self.subTest(limit=limit), self.assertRaises(GATE.GateError):
                    GATE.read_limited_bytes(Path("fixture"), limit)
            opened.assert_not_called()

    def test_fdopen_failure_closes_descriptor(self) -> None:
        """流包装失败仍释放已获取的描述符，不依赖GC回收。"""
        with mock.patch.object(os, "open", return_value=91), \
                mock.patch.object(os, "fstat", return_value=ReadProbe(b"{}").before), \
                mock.patch.object(os, "fdopen", side_effect=OSError("fixture")), \
                mock.patch.object(os, "close") as closed:
            with self.assertRaises(OSError):
                GATE.read_limited_bytes(Path("fixture"), 64)
        closed.assert_called_once_with(91)

    def test_fstat_failure_closes_stream(self) -> None:
        """打开后的元数据读取失败仍释放流。"""
        probe = ReadProbe(b"{}")
        with ExitStack() as stack:
            probe.install(stack)
            stack.enter_context(mock.patch.object(os, "fstat", side_effect=OSError("fixture")))
            with self.assertRaises(OSError):
                GATE.read_limited_bytes(Path("fixture"), 64)
        self.assertTrue(probe.closed)

    def test_read_failure_closes_stream(self) -> None:
        """正文读取失败必须关闭流，异常由CLI统一映射为脱敏类别。"""
        stream = mock.Mock()
        stream.__enter__ = mock.Mock(return_value=stream)
        stream.__exit__ = mock.Mock(return_value=False)
        stream.read.side_effect = OSError("fixture")
        with mock.patch.object(os, "open", return_value=91), \
                mock.patch.object(os, "fstat", return_value=ReadProbe(b"{}").before), \
                mock.patch.object(os, "fdopen", return_value=stream):
            with self.assertRaises(OSError):
                GATE.read_limited_bytes(Path("fixture"), 64)
        stream.__exit__.assert_called_once()

    def test_reader_disables_read_ahead_and_link_following(self) -> None:
        """读取预算不能被缓冲预读放大，打开标志必须拒绝末级链接和FIFO等待。"""
        probe = ReadProbe(b"{}")
        with ExitStack() as stack:
            probe.install(stack)
            opened = stack.enter_context(mock.patch.object(os, "open", return_value=91))
            wrapped = stack.enter_context(mock.patch.object(os, "fdopen", side_effect=probe.stream))
            self.assertEqual(GATE.read_limited_json(Path("fixture"), 64), {})
        opened.assert_called_once_with(
            Path("fixture"), os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
        wrapped.assert_called_once_with(91, "rb", buffering=0)
        self.assert_bounded(probe, 64)

    def test_regular_file_symlink_directory_and_fifo(self) -> None:
        """真实普通文件通过；末级链接、目录和FIFO必须快速拒绝。"""
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            regular = directory / "fixture.json"
            regular.write_bytes(b"{}")
            self.assertEqual(GATE.read_limited_json(regular, 64), {})
            link = directory / "linked.json"
            link.symlink_to(regular)
            fifo = directory / "pipe"
            os.mkfifo(fifo)
            for invalid in (link, directory, fifo):
                with self.subTest(kind=invalid.name):
                    result = subprocess.run(
                        [sys.executable, str(TESTS_DIR / "final_image_runtime_sbom_gate.py"),
                         "--spdx", str(invalid), "--fingerprints", str(regular)],
                        capture_output=True, text=True, check=False, timeout=3,
                    )
                    self.assertEqual(result.returncode, 2)
                    self.assertEqual(json.loads(result.stdout)["error_category"],
                                     "invalid_input_file")
                    self.assertNotIn(str(directory), result.stdout + result.stderr)

    def test_fingerprint_cli_rejects_oversize_and_link(self) -> None:
        """指纹真实文件超限或链接时输出固定错误类别，不泄露输入路径。"""
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            spdx = directory / "spdx.json"
            spdx.write_text(json.dumps(spdx_document()), encoding="utf-8")
            oversize = directory / "oversize.txt"
            oversize.write_bytes(b"x" * (GATE.MAX_FINGERPRINT_BYTES + 1))
            link = directory / "linked.txt"
            link.symlink_to(oversize)
            for target, category in ((oversize, "fingerprint_budget_exceeded"),
                                     (link, "invalid_input_file")):
                with self.subTest(category=category):
                    result = subprocess.run(
                        [sys.executable, str(TESTS_DIR / "final_image_runtime_sbom_gate.py"),
                         "--spdx", str(spdx), "--fingerprints", str(target)],
                        capture_output=True, text=True, check=False, timeout=3,
                    )
                    self.assertEqual(result.returncode, 2)
                    self.assertEqual(json.loads(result.stdout)["error_category"], category)
                    self.assertNotIn(str(directory), result.stdout + result.stderr)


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
        probe = ReadProbe(b"{}", reported_size=GATE.MAX_SPDX_BYTES + 1)
        with ExitStack() as stack:
            probe.install(stack)
            with self.assertRaises(GATE.GateError):
                GATE.read_limited_json(Path("fixture"), GATE.MAX_SPDX_BYTES)
        self.assertEqual(probe.requests, [])
        self.assertEqual(probe.bytes_read, 0)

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
