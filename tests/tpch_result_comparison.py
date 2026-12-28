"""验证 TPC-H 全量探针的逐页结果和准确性门禁。"""

from contextlib import ExitStack
from hashlib import sha256
import importlib.util
from io import StringIO
import json
import mmap
import os
from pathlib import Path
import socket
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "deploy/java-reference"))
import run_tpch_iceberg as tpch
import run_local_iceberg as local_iceberg
import verify_native_scan
from runtime_artifacts import loaded_duckdb_sha256


class TrinoProcessCleanupTest(unittest.TestCase):
    """验证 Trino launcher 停止超时不会掩盖原始查询异常，并在查询成功时把停止失败提升为 Gate 失败。"""
    def test_launcher_stop_timeout_preserves_query_error(self):
        query_error = TimeoutError("Native Q6 exceeded its query deadline")
        stop_error = subprocess.TimeoutExpired(["launcher", "stop"], 20)
        with TemporaryDirectory() as directory:
            with patch("run_local_iceberg.subprocess.run", side_effect=[None, stop_error]), \
                    patch.object(sys, "stderr", new_callable=StringIO) as errors:
                with self.assertRaises(TimeoutError) as raised:
                    with ExitStack() as stack:
                        local_iceberg.start_trino(
                            stack, Path("launcher"), Path(directory) / "native-coordinator", 8080,
                            True, "discovery.type=ANNOUNCE\n", "", {})
                        raise query_error
        self.assertIs(raised.exception, query_error)
        self.assertIn("native-coordinator", errors.getvalue())
        self.assertIn("TimeoutExpired", errors.getvalue())

    def test_launcher_stop_timeout_fails_successful_query_run(self):
        stop_error = subprocess.TimeoutExpired(["launcher", "stop"], 20)
        with TemporaryDirectory() as directory:
            with patch("run_local_iceberg.subprocess.run", side_effect=[None, stop_error]):
                with self.assertRaises(subprocess.TimeoutExpired) as raised:
                    with ExitStack() as stack:
                        local_iceberg.start_trino(
                            stack, Path("launcher"), Path(directory) / "native-coordinator", 8080,
                            True, "discovery.type=ANNOUNCE\n", "", {})
        self.assertIs(raised.exception, stop_error)


class ObjectStoreCleanupTest(unittest.TestCase):
    """验证 SeaweedFS 新旧就绪日志兼容、优雅停止、超时 SIGKILL、非零退出以及查询异常优先保留。"""
    def test_choose_ports_uses_ports_below_seaweedfs_ephemeral_warning_threshold(self):
        """验证测试端口避开 32768 以上的临时端口范围，并保持本次端口集合唯一。"""
        ports = local_iceberg.choose_ports(["127.0.0.1"] * 11)
        self.assertEqual(len(ports), 11)
        self.assertEqual(len(set(ports)), 11)
        self.assertTrue(all(20000 <= port < 32768 for port in ports))

    def test_choose_ports_shares_reservation_between_calls(self):
        """验证同一进程多次选号不会把同一低段端口分配给 Trino 和 SeaweedFS。"""
        reserved = set()
        main_ports = local_iceberg.choose_ports(["127.0.0.1"] * 6, reserved)
        object_ports = local_iceberg.choose_ports(["127.0.0.1"] * 11, reserved)
        self.assertEqual(len(main_ports), 6)
        self.assertEqual(len(object_ports), 11)
        self.assertEqual(set(main_ports).intersection(object_ports), set())
        self.assertEqual(reserved, set(main_ports).union(object_ports))

    def test_object_store_failure_message_includes_exit_code_and_log_tail(self):
        """验证进程提前退出时，失败信息直接携带退出码和有限日志尾部。"""
        service = Mock()
        service.poll.return_value = 255
        service.returncode = 255
        with TemporaryDirectory() as directory:
            log_path = Path(directory) / "object-store.log"
            log_path.write_text("master failed\nbind conflict\n", encoding="utf-8")
            message = local_iceberg.object_store_failure_message(log_path, service)
        self.assertIn("退出码 255", message)
        self.assertIn("master failed", message)
        self.assertIn("bind conflict", message)

    def test_coordinator_failure_message_includes_server_log_tail(self):
        """验证 Coordinator 超时会直接携带 server.log 尾部，避免 CI 只给抽象路径。"""
        with TemporaryDirectory() as directory:
            root = Path(directory)
            log_path = root / "data" / "var" / "log"
            log_path.mkdir(parents=True)
            (log_path / "server.log").write_text("coordinator bind failed\nAddress already in use\n", encoding="utf-8")
            with self.assertRaises(TimeoutError) as raised:
                local_iceberg.wait_for_coordinator("http://192.0.2.1:20003", root, timeout_seconds=0)
        message = str(raised.exception)
        self.assertIn("Coordinator did not start", message)
        self.assertIn("coordinator bind failed", message)
        self.assertIn("Address already in use", message)

    def test_object_store_ready_accepts_old_and_seaweedfs_457_logs(self):
        self.assertTrue(local_iceberg.object_store_ready("Iceberg service is ready\n"))
        self.assertTrue(local_iceberg.object_store_ready("  Iceberg      ready     0.0s\n"))
        self.assertFalse(local_iceberg.object_store_ready("  Iceberg      starting\n"))
        self.assertFalse(local_iceberg.object_store_ready("  Iceberg      not ready\n"))
        self.assertFalse(local_iceberg.object_store_ready("Iceberg service is not ready\n"))

    def test_object_store_stops_gracefully(self):
        service = Mock()
        service.poll.return_value = None
        service.wait.return_value = 0
        with ExitStack() as stack:
            local_iceberg.register_object_store_shutdown(stack, service)
        service.terminate.assert_called_once_with()
        service.wait.assert_called_once_with(timeout=120)
        service.kill.assert_not_called()

    def test_object_store_timeout_kills_and_fails_run(self):
        service = Mock()
        service.poll.return_value = None
        service.wait.side_effect = [subprocess.TimeoutExpired("weed", 1), -9]
        with self.assertRaisesRegex(RuntimeError, "SeaweedFS.*SIGKILL"):
            with ExitStack() as stack:
                local_iceberg.register_object_store_shutdown(stack, service, timeout=1)
        service.kill.assert_called_once_with()
        self.assertEqual(service.wait.call_count, 2)

    def test_object_store_cleanup_preserves_query_error(self):
        service = Mock()
        service.poll.return_value = 2
        original = ValueError("initial query failure")
        with patch.object(sys, "stderr", new_callable=StringIO) as errors:
            with self.assertRaises(ValueError) as raised:
                with ExitStack() as stack:
                    local_iceberg.register_object_store_shutdown(stack, service)
                    raise original
        self.assertIs(raised.exception, original)
        self.assertIn("SeaweedFS", errors.getvalue())
        self.assertIn("2", errors.getvalue())

    def test_object_store_nonzero_shutdown_fails_run(self):
        service = Mock()
        service.poll.return_value = None
        service.wait.return_value = 3
        with self.assertRaisesRegex(RuntimeError, "SeaweedFS.*3"):
            with ExitStack() as stack:
                local_iceberg.register_object_store_shutdown(stack, service)


class SnapshotReadbackTest(unittest.TestCase):
    """验证 Iceberg 快照回读证据先落盘，清理失败不覆盖已收集快照，快照漂移时不写成功回执。"""
    def test_snapshot_readback_survives_cleanup_failure(self):
        fixture = {"nation": {"snapshot": 1}, "region": {"snapshot": 2}}
        with TemporaryDirectory() as directory:
            receipt = Path(directory) / "snapshot-readback.json"
            with patch.object(tpch, "execute", side_effect=[("nation-read", [[1]]), ("region-read", [[2]])]):
                with self.assertRaisesRegex(RuntimeError, "cleanup failed"):
                    with ExitStack() as stack:
                        def fail_cleanup():
                            """作为 ExitStack 回调固定抛出清理失败，验证快照证据仍已落盘。"""
                            raise RuntimeError("cleanup failed")

                        stack.callback(fail_cleanup)
                        tpch.verify_fixture("http://example", fixture, evidence_path=receipt)
            self.assertEqual(json.loads(receipt.read_text()), {"tables": {
                "nation": {"query_id": "nation-read", "expected_snapshot": 1, "snapshots": [[1]]},
                "region": {"query_id": "region-read", "expected_snapshot": 2, "snapshots": [[2]]},
            }})

    def test_changed_snapshot_fails_without_success_receipt(self):
        with TemporaryDirectory() as directory:
            receipt = Path(directory) / "snapshot-readback.json"
            with patch.object(tpch, "execute", return_value=("changed", [[2]])):
                with self.assertRaisesRegex(RuntimeError, "nation.*changed"):
                    tpch.verify_fixture("http://example", {"nation": {"snapshot": 1}}, evidence_path=receipt)
            self.assertFalse(receipt.exists())


class RuntimeArtifactTest(unittest.TestCase):
    """验证从 /proc 映射和 inode 读取实际加载的 libduckdb，拒绝多映射、已删除或读取过程中变化的库。"""
    def test_duckdb_digest_uses_the_mapped_file(self):
        contents = b"DuckDB test artifact"
        with TemporaryDirectory(prefix="duckdb library ") as folder:
            library = Path(folder) / "libduckdb.so.2.0"
            library.write_bytes(contents)
            with library.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ):
                self.assertEqual(loaded_duckdb_sha256(os.getpid()), sha256(contents).hexdigest())
                library.unlink()
                library.write_bytes(b"replacement")
                with self.assertRaisesRegex(RuntimeError, "has been unlinked"):
                    loaded_duckdb_sha256(os.getpid())

    def test_duckdb_digest_requires_one_mapping(self):
        with self.assertRaisesRegex(RuntimeError, "found 0"):
            loaded_duckdb_sha256(os.getpid())


class NativeExpectedFailureTest(unittest.TestCase):
    """验证预期失败必须精确匹配 Trino errorName，避免把其他内部错误误判为合同通过。"""
    def test_expected_failure_requires_exact_error_name(self):
        with patch.object(verify_native_scan, "fetch", return_value={
            "id": "query", "error": {"errorName": "GENERIC_INTERNAL_ERROR"},
        }):
            with self.assertRaisesRegex(RuntimeError, "expected Trino error REMOTE_TASK_ERROR"):
                verify_native_scan.run_expected_failure("/coordinator", "SELECT lag(x) OVER ()", "REMOTE_TASK_ERROR")


class ComposeRuntimeArtifactTest(unittest.TestCase):
    """验证双 Worker 的镜像、二进制和 DuckDB 库身份一致，并保持查询失败与清理失败的原始优先级。"""
    @classmethod
    def setUpClass(cls):
        """加载 Compose Runner 模块并保存到测试类属性，避免每个用例重复导入或依赖真实 Docker 守护进程。"""
        runner = Path(__file__).resolve().parents[1] / "deploy/native-iceberg/run_demo.py"
        spec = importlib.util.spec_from_file_location("compose_runner", runner)
        cls.runner = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.runner)

    def read_runtime(self, changed=None, env=None):
        """用 mock 的 Docker 和容器 exec 输出构造双 Worker 运行时身份，供一致性、缺失和非法证据测试使用。"""
        def response(command, **_kwargs):
            """按 Docker 命令类型返回镜像 ID，或容器内二进制与 DuckDB 库摘要。"""
            if "images" in command:
                if changed == "missing":
                    return "[]"
                digest = "d" if changed == "image" and command[-1] == "native-b" else "a"
                return json.dumps([{"ID": "sha256:" + digest * 64}])
            node = command[command.index("exec") + 2]
            if changed == "invalid":
                return "bad\n"
            binary = "d" if changed == "binary" and node == "native-b" else "b"
            library = "e" if changed == "library" and node == "native-b" else "c"
            threads = "3\n4" if changed == "custom" else "2\n2"
            if changed == "drift" and node == "native-b":
                threads = "2\n3"
            return f"{binary * 64}  /proc/1/exe\n{library * 64}  /usr/local/lib/libduckdb.so\n{threads}\n"

        with patch.object(self.runner.subprocess, "check_output", side_effect=response):
            return self.runner.read_worker_artifacts(["docker", "compose", "-p", "fixture"], env or {})

    def test_compose_thread_overrides(self):
        """覆盖双节点配置透传、单节点漂移和两边同时忽略覆盖值。"""
        env = {"XDUCKDB_DUCKDB_THREADS": "3", "XDUCKDB_COMPUTE_THREADS": "4"}
        self.read_runtime("custom", env)
        with self.assertRaisesRegex(RuntimeError, "native-b: unexpected DuckDB"):
            self.read_runtime("drift")
        with self.assertRaisesRegex(RuntimeError, "native-a: unexpected DuckDB"):
            self.read_runtime(env=env)

    def test_compose_runtime_requires_matching_artifacts(self):
        actual = self.read_runtime()
        self.assertEqual(actual["native-a"], actual["native-b"])
        self.assertEqual(actual["native-a"], {
            "image_id": "sha256:" + "a" * 64, "worker_sha256": "b" * 64, "duckdb_library_sha256": "c" * 64,
        })
        for field in ("image", "binary", "library"):
            with self.subTest(field=field), self.assertRaisesRegex(RuntimeError, "different artifacts"):
                self.read_runtime(field)

    def test_compose_runtime_rejects_missing_or_invalid_evidence(self):
        for case, error in (("missing", "identify its Compose image"), ("invalid", "invalid Worker artifact digests")):
            with self.subTest(case=case), self.assertRaisesRegex(RuntimeError, error):
                self.read_runtime(case)

    def test_compose_keeps_query_failure_when_cleanup_also_fails(self):
        with TemporaryDirectory(prefix="compose-failure-", dir=os.getcwd()) as directory:
            output = Path(directory) / "result"
            query_error = socket.timeout("Java 取页超时")
            cleanup_error = subprocess.TimeoutExpired("docker compose down --volumes", 90)

            def run(command, **_kwargs):
                """模拟 Compose down 抛出清理超时，用于验证原始查询超时优先保留。"""
                if command[-2:] == ["down", "--volumes"]:
                    raise cleanup_error

            argv = ["run_demo.py", "--skip-build", "--output-dir", str(output)]
            with patch.object(sys, "argv", argv), \
                    patch.object(sys, "stderr", new_callable=StringIO) as errors, \
                    patch.object(self.runner.subprocess, "run", side_effect=run) as compose, \
                    patch.object(self.runner, "wait_for_coordinator"), \
                    patch.object(self.runner, "wait_for_worker_nodes"), \
                    patch.object(self.runner, "read_worker_artifacts", return_value={}), \
                    patch.object(self.runner, "verify", side_effect=query_error):
                with self.assertRaises(socket.timeout) as raised:
                    self.runner.main()

            self.assertIs(raised.exception, query_error)
            project = compose.call_args[0][0][3]
            self.assertIn(project, errors.getvalue())
            self.assertIn("down --volumes", errors.getvalue())
            self.assertFalse((output / "s3.json").exists())

    def test_compose_cleanup_failure_still_fails_a_successful_run(self):
        with TemporaryDirectory(prefix="compose-failure-", dir=os.getcwd()) as directory:
            output = Path(directory) / "result"
            cleanup_error = subprocess.CalledProcessError(1, "docker compose down --volumes")
            result = {"native": {"query_id": "query"}, "limits": [], "union_aggregations": [], "set_operations": []}
            shutdown = {"coordinator_observed": ["native-a"], "exit_codes": {"native-a": 0, "native-b": 0}}
            argv = ["run_demo.py", "--skip-build", "--output-dir", str(output)]

            with patch.object(sys, "argv", argv), \
                    patch.object(sys, "stdout", new_callable=StringIO), \
                    patch.object(sys, "stderr", new_callable=StringIO) as errors, \
                    patch.object(self.runner.subprocess, "run", side_effect=[None, cleanup_error]), \
                    patch.object(self.runner.subprocess, "check_output", return_value="[]"), \
                    patch.object(self.runner, "wait_for_coordinator"), \
                    patch.object(self.runner, "wait_for_worker_nodes"), \
                    patch.object(self.runner, "read_worker_artifacts", return_value={}), \
                    patch.object(self.runner, "verify", return_value=result), \
                    patch.object(self.runner, "verify_shutdown", return_value=shutdown):
                with self.assertRaises(subprocess.CalledProcessError) as raised:
                    self.runner.main()

            self.assertIs(raised.exception, cleanup_error)
            self.assertIn("down --volumes", errors.getvalue())
            self.assertTrue((output / "result.json").exists())
            self.assertFalse((output / "s3.json").exists())


class ProbeComparisonTest(unittest.TestCase):
    """验证分页流式写入、超时后复用同一 token、重试上限、探针部分结果保留和性能门禁字段解析。"""
    def test_pagination_streams_rows_without_retaining_them(self):
        pages = [
            {"id": "query", "data": [["中文\n"], [None]], "columns": [{"name": "x", "type": "varchar"}],
             "nextUri": "/next"},
            {"id": "query", "data": [["a"]]},
            {"state": "FINISHED", "finalQueryInfo": True, "queryStats": {
                "elapsedTime": "1ms", "peakUserMemoryReservation": "64B", "peakTotalMemoryReservation": "64B",
            }},
        ]
        output = StringIO()
        with patch.object(tpch, "fetch", side_effect=pages) as fetch:
            result = tpch.run_sql("/coordinator", "SELECT x", row_output=output, time_limit=480)
        fetch.assert_any_call("/coordinator/v1/statement", "SELECT x", "query_max_run_time=480s")
        self.assertEqual(result["row_count"], 3)
        self.assertEqual(result["rows"], [])
        self.assertEqual(result["columns"], [["x", "varchar"]])
        self.assertEqual((result["peak_user_memory"], result["peak_total_memory"]), ("64B", "64B"))
        self.assertEqual(output.getvalue().splitlines(), ['["\\u4e2d\\u6587\\n"]', "[null]", '["a"]'])

    def test_timed_out_result_get_reuses_the_same_token(self):
        pages = [
            {"id": "query", "data": [[1]], "nextUri": "/result/1"},
            socket.timeout(),
            {"id": "query", "data": [[2]]},
            {"state": "FINISHED", "finalQueryInfo": True, "queryStats": {
                "elapsedTime": "1ms", "peakUserMemoryReservation": "0B", "peakTotalMemoryReservation": "0B",
            }},
        ]
        with patch.object(tpch, "fetch", side_effect=pages) as fetch:
            result = tpch.run_sql("/coordinator", "SELECT x")
        self.assertEqual([request[0][0] for request in fetch.call_args_list],
                         ["/coordinator/v1/statement", "/result/1", "/result/1", "/coordinator/v1/query/query"])
        self.assertEqual(result["rows"], [[1], [2]])

    def test_result_get_stops_at_retry_limit_or_deadline(self):
        for deadline, attempts in ((10, 1), (20, 3)):
            with self.subTest(deadline=deadline), \
                    patch.object(tpch, "fetch", side_effect=socket.timeout()) as fetch, \
                    patch.object(tpch.time, "monotonic", return_value=10):
                with self.assertRaisesRegex(TimeoutError, "query"):
                    tpch.fetch_result_page("/result/1", "query", deadline)
                self.assertEqual(fetch.call_count, attempts)

    def test_probe_timeout_keeps_completed_cases_and_query_identity(self):
        def timeout(query_id):
            """构造并返回一次结果页超时异常，同时验证取页重试边界。"""
            with patch.object(tpch, "fetch", side_effect=socket.timeout()), self.assertRaises(TimeoutError) as failure:
                tpch.fetch_result_page("/result/1", query_id, tpch.time.monotonic() + 5)
            return failure.exception

        def completed(query_id):
            """构造带固定 Query ID、列和行数的成功结果，供批量探针统计。"""
            return {"query_id": query_id, "columns": [], "row_count": 3, "stages": [], "tasks": [],
                    "error": None, "causes": []}

        with TemporaryDirectory() as folder, \
                patch.object(tpch, "run_sql", side_effect=[
                    completed("java1"), completed("native1"), completed("java2"),
                    timeout("native2"),
                    timeout("java3"),
                ]), patch.object(tpch, "compare_probe", return_value="PASS") as compare:
            root = Path(folder)
            outcomes = tpch.run_probes("java", "native", {"lineitem": {"rows": 3}, "part": {"rows": 3}},
                                       root, False, 15)
            persisted = [json.loads(line) for line in (root / "probe-progress.jsonl").read_text().splitlines()]
        self.assertEqual(outcomes, persisted)
        self.assertEqual([row["status"] for row in outcomes], ["PASS", "FAIL_CLIENT_TIMEOUT", "FAIL_CLIENT_TIMEOUT"])
        self.assertEqual((outcomes[1]["java_query_id"], outcomes[1]["native_query_id"]), ("java2", "native2"))
        self.assertEqual(outcomes[2]["java_query_id"], "java3")
        self.assertIsNone(outcomes[2]["native_query_id"])
        self.assertEqual(compare.call_count, 1)

    def test_exact_rows_and_route(self):
        java = {"state": "FINISHED", "final_query_info": True, "columns": [["x", "varchar"]], "row_count": 3}
        stage = {"id": "stage", "state": "FINISHED", "coordinator_only": False}
        task = {"stage": "stage", "node": "native-a", "state": "FINISHED"}
        native = dict(java, stages=[stage], tasks=[task])
        reference = '["a"]\n[null]\n["a"]\n'
        reordered = '[null]\n["a"]\n["a"]\n'
        lost_duplicate = '[null]\n["a"]\n[null]\n'
        cases = [
            ("无序结果允许重新排列", reordered, native, False, "PASS"),
            ("有序结果必须匹配顺序", reordered, native, True, "FAIL_RESULT"),
            ("无序结果保留重复次数", lost_duplicate, native, False, "FAIL_RESULT"),
            ("有序结果和 NULL 一致", reference, native, True, "PASS"),
            ("Java 计算节点触发路由失败", reference, dict(native, tasks=[dict(task, node="java-a")]), True, "FAIL_ROUTE"),
            ("数据 Stage 未完成触发路由失败", reference, dict(native, stages=[dict(stage, state="CANCELED")]), True,
             "FAIL_ROUTE"),
            ("行数须等于快照", reference, dict(native, row_count=2), True, "FAIL_RESULT"),
            ("列类型须一致", reference, dict(native, columns=[["x", "bigint"]]), True, "FAIL_RESULT"),
        ]
        with TemporaryDirectory() as folder:
            for index, (name, rows, result, ordered, expected) in enumerate(cases):
                with self.subTest(name):
                    java_path = Path(folder) / f"{index}-java.jsonl"
                    native_path = Path(folder) / f"{index}-native.jsonl"
                    java_path.write_text(reference, encoding="ascii")
                    native_path.write_text(rows, encoding="ascii")
                    status = tpch.compare_probe(java, result, java_path, native_path, ordered=ordered, expected_rows=3)
                    self.assertEqual(status, expected)

    def java_result(self):
        """提供含数据 Stage 和真实节点名的终态样例。"""
        return {"state": "FINISHED", "final_query_info": True, "rows": [[1]], "columns": [["x", "bigint"]],
                "stages": [{"id": "s", "state": "FINISHED", "coordinator_only": False}],
                "tasks": [{"stage": "s", "node": "java-a", "state": "FINISHED"}]}

    def test_single_java_coordinator_route_is_scoped_to_compose(self):
        java = self.java_result()
        java["tasks"][0]["node"] = "compose-reference"
        native = self.java_result()
        native["tasks"][0]["node"] = "native-b"
        for nodes, status in (({"compose-reference"}, "PASS"), (tpch.JAVA_NODES, "FAIL_ROUTE")):
            with self.subTest(nodes=nodes), TemporaryDirectory() as folder, \
                    patch.object(tpch, "run_sql", side_effect=[java, native]):
                outcomes = tpch.run_cases("java", "native", [("q01", "", "SELECT 1")], Path(folder), java_nodes=nodes)
                self.assertEqual(outcomes, {status: 1})

    def test_java_concurrency_checks_route_rows_and_recovery(self):
        reference = self.java_result()
        for node, rows, status in (("java-b", [[1]], "PASS"), ("native-a", [[1]], "FAIL_ROUTE"),
                                   ("java-a", [[2]], "FAIL_RESULT")):
            candidate = self.java_result()
            candidate["tasks"][0]["node"] = node
            candidate["rows"] = rows
            with self.subTest(node=node, rows=rows), TemporaryDirectory() as folder, \
                    patch.object(tpch, "run_sql", return_value=candidate), \
                    patch.object(tpch, "process_cpu", return_value=0), \
                    patch.object(tpch, "process_memory", return_value=0):
                root = Path(folder)
                (root / "cases.jsonl").write_text(json.dumps({"case": "q06", "java": reference}))
                load = tpch.concurrent_queries("java", [], [("q06", "", "SELECT 1")], root, [2], 1, topology="java")
                self.assertEqual(load["counts"], {status: 2})
                self.assertEqual(load["post_load"], status)
                self.assertIn("java", json.loads((root / "java-post-load.json").read_text()))
                self.assertEqual(len((root / "java-concurrent.jsonl").read_text().splitlines()), 2)

    def test_aggregation_gate_requires_both_pipeline_paths(self):
        result = self.java_result()
        cases = (
            ({"scan": {"scan": 2}, "final": {"final": True}}, "PASS"),
            ({"scan": {"scan": 0}, "final": {"final": True}}, "FAIL_ENGINE_PATH"),
            ({"scan": {"scan": 2}, "final": {"final": False}}, "FAIL_ENGINE_PATH"),
            ({"scan": {"scan": 2}, "final": {}}, "FAIL_ENGINE_PATH"),
        )
        for readback, expected in cases:
            with self.subTest(readback=readback), TemporaryDirectory() as folder, \
                    patch.object(tpch, "run_sql", side_effect=lambda *args: dict(result)), \
                    patch.object(tpch, "compare", return_value="PASS"), \
                    patch.object(tpch, "pipeline_readback", return_value=readback):
                root = Path(folder)
                outcome = tpch.run_cases("java", "native", [("q01", "template", "SELECT 1")], root,
                                         required_scan_aggregation=["q01"], required_final_aggregation=["q01"], native_ports={})
                self.assertEqual(outcome, {expected: 1})
                case = json.loads((root / "cases.jsonl").read_text())
                self.assertEqual(case["native"]["scan_aggregation_splits"], readback["scan"])
                self.assertEqual(case["native"]["final_aggregation_tasks"], readback["final"])

    def test_query_timeout_keeps_both_sides_and_runs_later_cases(self):
        completed = dict(self.java_result(), query_id="java-finished")
        queries = [(f"q0{i}", "template", f"SELECT {i}") for i in range(1, 4)]
        with TemporaryDirectory() as folder, patch.object(tpch, "run_sql", side_effect=[
            tpch.ResultPageTimeout("java-timeout", "fixture"),
            completed, tpch.ResultPageTimeout("native-timeout", "fixture"),
            completed, {"state": "FINISHED", "query_id": "native-finished"},
        ]) as run, patch.object(tpch, "compare", return_value="PASS") as compare:
            root = Path(folder)
            outcome = tpch.run_cases("java", "native", queries, root)
            records = [json.loads(line) for line in (root / "cases.jsonl").read_text().splitlines()]
        self.assertEqual(outcome, {"FAIL_CLIENT_TIMEOUT": 2, "PASS": 1})
        self.assertEqual([record["case"] for record in records], ["q01", "q02", "q03"])
        self.assertEqual((records[0]["timeout_engine"], records[0]["java"]["query_id"],
                          records[0]["native"]["state"]), ("java", "java-timeout", "NOT_RUN"))
        self.assertEqual((records[1]["timeout_engine"], records[1]["java"], records[1]["native"]["query_id"]),
                         ("native", completed, "native-timeout"))
        self.assertEqual(run.call_count, 5)
        compare.assert_called_once()

    def test_join_aggregation_gate_requires_completion_marker(self):
        stage = {"id": "query.1", "plan": {"nodes": [{"type": "join"}, {"type": "aggregation", "step": "PARTIAL"}]}}
        native = {"stages": [stage], "tasks": [{"stage": stage["id"], "node": "native-a", "id": "query.1.0.0"}]}
        for marker, expected in (("true", 1), ("false", 0), (None, 0)):
            with self.subTest(marker=marker), patch.dict(tpch.os.environ, XDUCKDB_TRINO_SHARED_SECRET="fixture"), \
                    patch.object(tpch, "urlopen") as fetch:
                headers = {"X-XDuckDB-Pipeline-Joins": "1", "X-XDuckDB-Pipeline-Aggregations": "1"}
                if marker is not None:
                    headers["X-XDuckDB-Join-Aggregation"] = marker
                fetch.return_value.__enter__.return_value.headers = headers
                actual = tpch.pipeline_readback(native, {"native-a": 8080}, (), (), {"1"})
                self.assertEqual(actual, {"join_aggregation": {"query.1.0.0": expected}})
        stage["plan"]["nodes"].extend({"type": "aggregation", "step": step}
                                      for step in ("FINAL", "PARTIAL", "FINAL"))
        with patch.dict(tpch.os.environ, XDUCKDB_TRINO_SHARED_SECRET="fixture"), patch.object(tpch, "urlopen") as fetch:
            headers = {"X-XDuckDB-Pipeline-Joins": "1", "X-XDuckDB-Join-Aggregation": "true",
                       "X-XDuckDB-Join-Input-Aggregation": "true", "X-XDuckDB-Pipeline-Aggregations": "3"}
            fetch.return_value.__enter__.return_value.headers = headers
            self.assertEqual(tpch.pipeline_readback(native, {"native-a": 8080}, (), (), {"1"}),
                             {"join_aggregation": {"query.1.0.0": 0}})
            headers["X-XDuckDB-Pipeline-Aggregations"] = "4"
            self.assertEqual(tpch.pipeline_readback(native, {"native-a": 8080}, (), (), {"1"}),
                             {"join_aggregation": {"query.1.0.0": 1}})

    def test_join_input_aggregation_gate_checks_each_task(self):
        stage = {"id": "query.2", "plan": {"nodes": [
            {"type": "join"}, {"type": "join"}, {"type": "aggregation", "step": "FINAL"},
            {"type": "aggregation", "step": "PARTIAL"}]}}
        ids = ("query.2.0.0", "query.2.1.0")
        native = {"stages": [stage], "tasks": [
            {"stage": stage["id"], "node": "native-a", "id": task_id} for task_id in ids]}
        with patch.dict(tpch.os.environ, XDUCKDB_TRINO_SHARED_SECRET="fixture"), \
                patch.object(tpch, "urlopen") as fetch:
            responses = []
            for marker in ("true", "false"):
                responses.append({"X-XDuckDB-Pipeline-Joins": "2", "X-XDuckDB-Pipeline-Aggregations": "1",
                                  "X-XDuckDB-Join-Input-Aggregation": marker})
            fetch.return_value.__enter__.side_effect = [type("Response", (), {"headers": headers})()
                                                        for headers in responses]
            actual = tpch.pipeline_readback(native, {"native-a": 8080}, (), (), (), {"2"})
            self.assertEqual(actual, {"join_input_aggregation": {ids[0]: 2, ids[1]: 0}})

    def test_task_timing_requires_matching_terminal_identity(self):
        task_id = "query.2.0.0"
        native = {"stages": [{"id": "query.2", "coordinator_only": False},
                             {"id": "query.3", "coordinator_only": True}],
                  "tasks": [{"stage": "query.2", "node": "native-a", "id": task_id},
                            {"stage": "query.3", "node": "coordinator", "id": "query.3.0.0"}]}
        timing = {"scan_ns": 5, "partition_encode_ns": 6, "output_blocked_ns": 7, "fetch_ns": 0,
                  "fetch_attempts": 0, "fetch_empty": 0, "fetch_retries": 0,
                  "input_first_ns": None, "input_last_ns": None}
        info = {"taskId": task_id, "nodeId": "native-a", "state": "FINISHED"}
        with patch.dict(tpch.os.environ, XDUCKDB_TRINO_SHARED_SECRET="fixture"), \
                patch.object(tpch, "urlopen") as fetch, patch.object(tpch.json, "load") as load:
            load.return_value = {"taskStatus": info}
            response = fetch.return_value.__enter__.return_value
            response.headers = {"X-XDuckDB-Task-Timing": json.dumps(timing)}
            self.assertEqual(tpch.task_timing_readback(native, {"native-a": 8080}), {task_id: timing})
            fetch.assert_called_once()
            for mismatch in ({"taskId": "query.2.1.0"}, {"nodeId": "native-b"}, {"state": "RUNNING"}):
                load.return_value = {"taskStatus": dict(info, **mismatch)}
                with self.assertRaisesRegex(ValueError, "terminal Task"):
                    tpch.task_timing_readback(native, {"native-a": 8080})
            load.return_value = {"taskStatus": info}
            response.headers["X-XDuckDB-Task-Timing"] = json.dumps(dict(timing, input_first_ns=10, input_last_ns=9))
            with self.assertRaisesRegex(ValueError, "input page times"):
                tpch.task_timing_readback(native, {"native-a": 8080})
            response.headers.clear()
            with self.assertRaises(KeyError):
                tpch.task_timing_readback(native, {"native-a": 8080})

    def test_exchange_timing_checks_producer_identity_and_milestone_order(self):
        task = {"id": "query.2.0.0", "node": "native-a"}
        producer = "query.3.0.0"
        request = tpch.worker_task_request(task, {"native-a": 8080}, "fixture")
        edge = {"producer": producer, "buffer": 0, "available_ns": 1, "first_request_ns": 5,
                "first_response_ns": 10, "first_input_ns": 11, "last_input_ns": 16, "eos_ns": 20,
                "accepted_bytes": 27, "accepted_pages": 1}
        acknowledgements = [{"bytes": 38, "first_ns": 20, "last_ns": 25},
                            {"bytes": 0, "first_ns": None, "last_ns": None}]
        duckdb_work = {"remote_pages_decoded": 1, "input_rows": 2, "page_framing_ns": 2,
                       "page_decode_ns": 3, "input_chunk_ns": 4, "join_step_ns": 19}
        record = {"task_id": task["id"], "node_id": task["node"], "first_output_ns": 17,
                  "partition_first_output_ns": [17, None], "partition_acknowledgements": acknowledgements,
                  "inputs_truncated": False, "inputs": [edge], "duckdb_work": duckdb_work}
        with patch.object(tpch, "urlopen") as fetch, patch.object(tpch.json, "load") as load:
            load.return_value = record
            self.assertEqual(tpch.exchange_timing_readback(request, task, {producer}), record)
            outgoing = fetch.call_args[0][0]
            self.assertEqual(outgoing.full_url, request.full_url + "/exchange-timing")
            self.assertEqual(outgoing.headers, request.headers)
            for invalid in (dict(edge, first_input_ns=9), dict(edge, producer="other.3.0.0"),
                            dict(edge, first_response_ns=None), dict(edge, accepted_bytes=-1),
                            dict(edge, accepted_pages=0)):
                load.return_value = dict(record, inputs=[invalid])
                with self.assertRaises(ValueError):
                    tpch.exchange_timing_readback(request, task, {producer})
            load.return_value = dict(record, inputs=[edge, edge])
            with self.assertRaisesRegex(ValueError, "producer or buffer"):
                tpch.exchange_timing_readback(request, task, {producer})
            for invalid in (acknowledgements[:1], [dict(acknowledgements[0], first_ns=16), acknowledgements[1]],
                            [acknowledgements[0], {"bytes": 1, "first_ns": 20, "last_ns": 21}]):
                load.return_value = dict(record, partition_acknowledgements=invalid)
                with self.assertRaisesRegex(ValueError, "acknowledgement"):
                    tpch.exchange_timing_readback(request, task, {producer})
            for invalid in ({}, dict(duckdb_work, page_decode_ns=-1), dict(duckdb_work, input_rows=True)):
                load.return_value = dict(record, duckdb_work=invalid)
                with self.assertRaisesRegex(ValueError, "DuckDB work"):
                    tpch.exchange_timing_readback(request, task, {producer})
            load.return_value = {key: value for key, value in record.items() if key != "duckdb_work"}
            self.assertEqual(tpch.exchange_timing_readback(request, task, {producer}), load.return_value)


if __name__ == "__main__":
    unittest.main()
