#!/usr/bin/env python3
"""Native Compose 失败诊断归档的聚焦合同测试。"""

from __future__ import annotations

import importlib.util
import io
import json
import contextlib
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


TESTS_DIR = Path(__file__).resolve().parent
RUNNER_PATH = TESTS_DIR.parent / "deploy" / "native-iceberg" / "run_demo.py"
SPEC = importlib.util.spec_from_file_location("native_compose_runner", RUNNER_PATH)
RUNNER = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
sys.modules[SPEC.name] = RUNNER
SPEC.loader.exec_module(RUNNER)


class _ListStream:
    """收集文本流写入，用于验证脱敏包装器。"""

    def __init__(self, output):
        """保存输出列表，供 write 把脱敏后的文本块追加为可断言内容。"""
        self.output = output

    def write(self, text):
        """写入测试流或证据文件，并保留调用方要求的文本内容。"""
        self.output.append(text)
        return len(text)

    def flush(self):
        """冲刷测试流或证据缓冲区，使已写入内容可被后续断言读取。"""
        return None


class NativeComposeDiagnosticsTest(unittest.TestCase):
    """覆盖 Compose 诊断脱敏、失败证据落盘和诊断采集自身容错，防止密钥进入日志、traceback 或报告。"""
    def test_redacts_fixture_secret_and_jwt(self) -> None:
        secret = "fixture-secret-value-123456"
        jwt = (
            "eyJhbGciOiJIUzI1NiJ9."
            "eyJzdWIiOiJ0ZXN0In0."
            "signature-part"
        )
        env = {"XDUCKDB_FIXTURE_WRITE_SECRET": secret, "PATH": "/usr/bin"}
        text = f"authorization {jwt} secret={secret} path=/usr/bin"

        redacted = RUNNER.redact_diagnostic_text(text, env)

        self.assertNotIn(secret, redacted)
        self.assertNotIn(jwt, redacted)
        self.assertIn("[REDACTED_SECRET]", redacted)
        self.assertIn("[REDACTED_JWT]", redacted)
        self.assertIn("/usr/bin", redacted)

    def test_redacts_structured_jdbc_password_assignment(self) -> None:
        text = (
            "Creating catalog with properties: "
            "{jdbc.password=password, s3.path-style-access=true, "
            "s3.endpoint=http://storage:8333}"
        )

        redacted = RUNNER.redact_secret_assignments(text)

        self.assertIn("jdbc.password=[REDACTED_SECRET]", redacted)
        self.assertNotIn("jdbc.password=password", redacted)
        self.assertIn("s3.path-style-access=true", redacted)
        self.assertIn("s3.endpoint=http://storage:8333", redacted)

    def test_collect_failure_diagnostics_writes_stage_and_compose_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            output_dir = Path(temporary)
            diagnostics_dir = output_dir / "diagnostics"
            dynamic_secret = "dynamic-diagnostic-secret-value-654321"
            error = TimeoutError(
                "Trino coordinator did not start "
                "reader-secret-value "
                f"{dynamic_secret}"
            )
            compose = ["docker", "compose", "-p", "project"]
            env = {"XDUCKDB_FIXTURE_READ_SECRET": "reader-secret-value"}

            def run(command, **kwargs):
                """模拟 Compose 子进程，logs 返回含动态密钥的诊断文本，其他命令返回镜像 JSON。"""
                if "logs" in command:
                    stdout = (
                        "native-a ready\n"
                        "reader-secret-value\n"
                        f"{dynamic_secret}\n"
                    )
                else:
                    stdout = json.dumps([{"ID": "sha256:" + "a" * 64}])
                return RUNNER.subprocess.CompletedProcess(
                    command, 0, stdout=stdout, stderr="",
                )

            with patch.object(RUNNER.subprocess, "run", side_effect=run):
                RUNNER.collect_failure_diagnostics(
                    compose,
                    env,
                    diagnostics_dir,
                    "wait for coordinator",
                    error,
                    [dynamic_secret],
                )

            failure = json.loads((diagnostics_dir / "failure.json").read_text())
            self.assertEqual(failure["stage"], "wait for coordinator")
            self.assertEqual(failure["error_type"], "TimeoutError")
            self.assertIn("Trino coordinator", failure["error"])
            self.assertNotIn("reader-secret-value", json.dumps(failure))
            self.assertNotIn(dynamic_secret, json.dumps(failure))
            self.assertIn("TimeoutError", (diagnostics_dir / "traceback.txt").read_text())
            self.assertNotIn("reader-secret-value", (diagnostics_dir / "traceback.txt").read_text())
            self.assertNotIn(dynamic_secret, (diagnostics_dir / "traceback.txt").read_text())

            ps = (diagnostics_dir / "compose-ps.txt").read_text()
            logs = (diagnostics_dir / "compose-logs.log").read_text()
            self.assertIn("docker compose -p project ps --all", ps)
            self.assertIn("native-a ready", logs)
            self.assertNotIn("reader-secret-value", logs)
            self.assertNotIn(dynamic_secret, logs)
            self.assertIn("[REDACTED_SECRET]", logs)
            self.assertGreaterEqual(logs.count("[REDACTED_SECRET]"), 2)

    def test_diagnostic_collection_error_does_not_raise(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            diagnostics_dir = Path(temporary) / "diagnostics"

            def fail_mkdir(*args, **kwargs):
                """强制 mkdir 抛出 OSError，验证诊断归档失败不会掩盖原始查询错误。"""
                raise OSError("disk unavailable")

            with patch.object(Path, "mkdir", side_effect=fail_mkdir):
                RUNNER.collect_failure_diagnostics(
                    ["docker", "compose"], {}, diagnostics_dir, "build", RuntimeError("original"),
                )


class RedactStreamTest(unittest.TestCase):
    """覆盖流式脱敏、握手动态密钥学习、长密钥优先替换以及测试后环境变量恢复。"""
    def test_redact_stream_filters_lines(self) -> None:
        secret = "stream-secret-value-123456"
        original_env = RUNNER.os.environ.copy()
        RUNNER.os.environ["XDUCKDB_FIXTURE_STREAM_SECRET"] = secret
        output = []
        source = io.StringIO(f"token={secret}\n")
        target = _ListStream(output)
        try:
            RUNNER.redact_stream(source, target)
        finally:
            RUNNER.os.environ.clear()
            RUNNER.os.environ.update(original_env)

        self.assertEqual("".join(output), "token=[REDACTED_SECRET]\n")

    def test_redact_stream_learns_runtime_secrets_from_handshake(self) -> None:
        runtime_secret = "runtime-generated-secret-value-123456"
        handshake = RUNNER.redaction_handshake_line([runtime_secret])
        source = io.StringIO(f"{handshake}\nseen={runtime_secret}\n")
        output = []
        target = _ListStream(output)

        RUNNER.redact_stream(source, target)

        rendered = "".join(output)
        self.assertNotIn(runtime_secret, rendered)
        self.assertNotIn(handshake, rendered)
        self.assertIn("[REDACTED_REDACTION_HANDSHAKE]", rendered)
        self.assertIn("seen=[REDACTED_SECRET]", rendered)

    def test_redact_diagnostic_text_sorts_long_dynamic_values_first(self) -> None:
        short_secret = "prefix-secret"
        long_secret = "prefix-secret-value-123456"

        redacted = RUNNER.redact_diagnostic_text(
            f"{short_secret} {long_secret}",
            {},
            [short_secret, long_secret],
        )

        self.assertNotIn(short_secret, redacted)
        self.assertNotIn(long_secret, redacted)
        self.assertEqual(redacted.count("[REDACTED_SECRET]"), 2)

    def test_main_emits_redaction_handshake_before_compose_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            output_dir = Path(temporary) / "ci-native-compose"
            output_dir.mkdir()
            original_argv = RUNNER.sys.argv
            RUNNER.sys.argv = ["run_demo.py", "--output-dir", str(output_dir)]
            calls = []
            stderr = io.StringIO()

            def run(command, **kwargs):
                """记录 Compose 命令；首次 build 调用失败，后续调用返回成功空结果。"""
                calls.append(command)
                if len(calls) == 1:
                    raise RUNNER.subprocess.CalledProcessError(1, command)
                return RUNNER.subprocess.CompletedProcess(command, 0, stdout="", stderr="")

            try:
                with patch.dict(RUNNER.os.environ, {"XDUCKDB_REDACTION_HANDSHAKE": "1"}):
                    with patch.object(RUNNER.subprocess, "run", side_effect=run):
                        with contextlib.redirect_stderr(stderr):
                            with self.assertRaises(RUNNER.subprocess.CalledProcessError):
                                RUNNER.main()
            finally:
                RUNNER.sys.argv = original_argv

            handshake = stderr.getvalue().strip().splitlines()[0]
            secrets = RUNNER.parse_redaction_handshake(handshake)
            self.assertIsNotNone(secrets)
            self.assertEqual(len(secrets), 3)
            self.assertTrue(all(secret and secret not in handshake for secret in secrets))
            self.assertIn("docker compose build native-a", json.loads(
                (output_dir / "diagnostics" / "failure.json").read_text()
            )["stage"])

    def test_main_does_not_emit_handshake_without_explicit_filter_contract(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            output_dir = Path(temporary) / "ci-native-compose"
            output_dir.mkdir()
            original_argv = RUNNER.sys.argv
            RUNNER.sys.argv = ["run_demo.py", "--output-dir", str(output_dir)]
            stderr = io.StringIO()

            def run(command, **kwargs):
                """始终让 Compose 调用失败，用于验证未启用握手时不输出脱敏协议行。"""
                raise RUNNER.subprocess.CalledProcessError(1, command)

            try:
                with patch.dict(RUNNER.os.environ, {}, clear=False):
                    RUNNER.os.environ.pop("XDUCKDB_REDACTION_HANDSHAKE", None)
                    with patch.object(RUNNER.subprocess, "run", side_effect=run):
                        with contextlib.redirect_stderr(stderr):
                            with self.assertRaises(RUNNER.subprocess.CalledProcessError):
                                RUNNER.main()
            finally:
                RUNNER.sys.argv = original_argv

            self.assertNotIn(RUNNER.REDACTION_HANDSHAKE_PREFIX, stderr.getvalue())

class ExistingOutputDirectoryTest(unittest.TestCase):
    """覆盖 CI 预建输出目录时 Compose Runner 仍能写入失败诊断并保留原始失败阶段。"""
    def test_main_accepts_ci_precreated_output_directory(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            output_dir = Path(temporary) / "ci-native-compose"
            (output_dir / "diagnostics").mkdir(parents=True)
            original_argv = RUNNER.sys.argv
            RUNNER.sys.argv = ["run_demo.py", "--output-dir", str(output_dir)]
            calls = []

            def run(command, **kwargs):
                """记录命令并让首次 build 失败，验证预建输出目录仍能写入 failure.json。"""
                calls.append(command)
                if len(calls) == 1:
                    raise RUNNER.subprocess.CalledProcessError(1, command)
                return RUNNER.subprocess.CompletedProcess(command, 0, stdout="", stderr="")

            try:
                with patch.object(RUNNER.subprocess, "run", side_effect=run):
                    with contextlib.redirect_stderr(io.StringIO()):
                        with self.assertRaises(RUNNER.subprocess.CalledProcessError):
                            RUNNER.main()
            finally:
                RUNNER.sys.argv = original_argv

            self.assertTrue(output_dir.is_dir())
            self.assertTrue((output_dir / "diagnostics" / "failure.json").is_file())
            self.assertIn("docker compose build native-a", json.loads(
                (output_dir / "diagnostics" / "failure.json").read_text()
            )["stage"])


if __name__ == "__main__":
    unittest.main()
