"""验证 TPC-H 全量探针的逐页结果和准确性门禁。"""

from io import StringIO
import json
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "deploy/java-reference"))
import run_tpch_iceberg as tpch


class ProbeComparisonTest(unittest.TestCase):
    def test_pagination_streams_rows_without_retaining_them(self):
        pages = [
            {"id": "query", "data": [["中文\n"], [None]], "columns": [{"name": "x", "type": "varchar"}],
             "nextUri": "/next"},
            {"id": "query", "data": [["a"]]},
            {"state": "FINISHED", "finalQueryInfo": True, "queryStats": {"elapsedTime": "1ms"}},
        ]
        output = StringIO()
        with patch.object(tpch, "fetch", side_effect=pages) as fetch:
            result = tpch.run_sql("/coordinator", "SELECT x", row_output=output, time_limit=480)
        fetch.assert_any_call("/coordinator/v1/statement", "SELECT x", "query_max_run_time=480s")
        self.assertEqual(result["row_count"], 3)
        self.assertEqual(result["rows"], [])
        self.assertEqual(result["columns"], [["x", "varchar"]])
        self.assertEqual(output.getvalue().splitlines(), ['["\\u4e2d\\u6587\\n"]', "[null]", '["a"]'])

    def test_timed_out_result_get_reuses_the_same_token(self):
        pages = [
            {"id": "query", "data": [[1]], "nextUri": "/result/1"},
            socket.timeout(),
            {"id": "query", "data": [[2]]},
            {"state": "FINISHED", "finalQueryInfo": True, "queryStats": {"elapsedTime": "1ms"}},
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

    def test_aggregation_gate_requires_both_pipeline_paths(self):
        result = {"state": "FINISHED"}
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


if __name__ == "__main__":
    unittest.main()
