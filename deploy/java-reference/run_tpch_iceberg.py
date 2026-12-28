"""用 Trino 484 的公开 TPC-H 查询验证同一份 Iceberg 数据上的 Java 和 XDuckDB。"""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, nullcontext
import filecmp
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import socket
import statistics
import subprocess
from threading import Barrier
from tempfile import TemporaryDirectory
import time
from types import SimpleNamespace
from urllib.request import Request, urlopen

from run_local_iceberg import (
    ENVIRONMENT, choose_ports, initialize_catalog, sha256, start_object_store, start_trino, wait_for_coordinator,
)
from run_iceberg_benchmark import launch_on, process_cpu, process_memory
from runtime_artifacts import loaded_duckdb_sha256
from verify import execute, fetch
from verify_native_scan import start_worker, worker_task_token
from verify_projection_suite import wait_for_worker_nodes


TRINO_484 = "e2d50bb733e193607c44be84ad80ce2430ba1d01"
SQL_ROOT = "testing/trino-benchmark-queries/src/main/resources/sql/trino/tpch"
TABLES = ("nation", "region", "customer", "supplier", "part", "partsupp", "orders", "lineitem")
JAVA_NODES = {"java-a", "java-b"}
NATIVE_NODES = {"native-a", "native-b"}
QUERY_RUN_LIMIT_SECONDS = 180
DURATION_TO_MS = {"ns": 1e-6, "us": 1e-3, "ms": 1, "s": 1000, "m": 60000, "h": 3600000, "d": 86400000}


class ResultPageTimeout(TimeoutError):
    """保留超时查询 ID，使批量 Runner 能把客户端超时绑定到具体 Query，并继续记录后续用例。"""
    def __init__(self, query_id, message):
        """保存 Query ID，使批量 Runner 能把取页超时归因到具体查询。"""
        super().__init__(f"{query_id}: {message}")
        self.query_id = query_id


def elapsed_ms(duration):
    """把 Trino duration 文本换算为毫秒，并拒绝未知时间单位。"""
    match = re.fullmatch(r"(\d+(?:\.\d+)?)([a-z]+)", duration)
    if not match or match[2] not in DURATION_TO_MS:
        raise ValueError(f"Unexpected Trino query duration: {duration}")
    return float(match[1]) * DURATION_TO_MS[match[2]]


def fetch_result_page(uri, query_id, deadline):
    # Trino 缓存最后一个 token 的响应。只有对同一结果页的 GET 可以安全重试。
    """获取 Coordinator 结果页；仅对可安全重试的同 token GET 重试。"""
    for attempt in range(3):
        try:
            return fetch(uri)
        except socket.timeout as error:
            if attempt == 2 or time.monotonic() >= deadline:
                raise ResultPageTimeout(query_id, "Coordinator 结果取页超时") from error


def run_sql(endpoint, sql, fragments=None, *, pids=(), row_output=None,
            time_limit=QUERY_RUN_LIMIT_SECONDS, session_properties=()):
    # 由 Coordinator 结束超时查询，使 Runner 能保存终态与 Task 并继续其余用例。
    """提交 SQL、分页读取结果并收集 QueryInfo、Stage、Task 和失败原因。"""
    cpu_start = process_cpu(pids) if pids else None
    started = time.monotonic()
    session = ",".join((f"query_max_run_time={time_limit}s", *session_properties))
    page = fetch(endpoint + "/v1/statement", sql, session)
    query_id = page["id"]
    rows = []
    row_count = 0
    encode_row = json.JSONEncoder(separators=(",", ":")).encode
    columns = []
    deadline = time.monotonic() + time_limit + 15
    while True:
        batch = page.get("data", [])
        row_count += len(batch)
        if row_output is None:
            rows.extend(batch)
        else:
            row_output.write("".join(encode_row(row) + "\n" for row in batch))
        columns = page.get("columns", columns)
        if not page.get("nextUri") or "error" in page:
            break
        if time.monotonic() >= deadline:
            raise ResultPageTimeout(query_id, "Coordinator 未在查询时限后返回终态")
        page = fetch_result_page(page["nextUri"], query_id, deadline)

    client_wall_ms = (time.monotonic() - started) * 1000
    worker_cpu = process_cpu(pids) - cpu_start if pids else None
    query_url = endpoint + "/v1/query/" + query_id
    query = fetch(query_url)
    final_deadline = time.monotonic() + 5
    while not query["finalQueryInfo"] and time.monotonic() < final_deadline:
        time.sleep(0.05)
        query = fetch(query_url)
    failure = query.get("failureInfo") or page.get("error", {}).get("failureInfo") or {}
    causes = []
    while failure and len(causes) < 8:
        causes.append({key: failure[key] for key in ("type", "message") if key in failure})
        failure = failure.get("cause")

    tasks = []
    stages = []
    for stage in (query.get("stages") or {}).get("stages", []):
        plan = stage.get("plan")
        if fragments is not None and plan:
            fragments[plan["id"]] = plan
        stages.append({
            "id": stage["stageId"], "state": stage["state"],
            "coordinator_only": stage["coordinatorOnly"],
            "plan": summarize_fragment(plan) if plan else None,
        })
        for task in stage["tasks"]:
            status = task["taskStatus"]
            stats = task["stats"]
            failure = next(iter(status.get("failures") or []), {})
            tasks.append({
                "stage": stage["stageId"], "id": status["taskId"],
                "node": status["nodeId"], "state": status["state"],
                "exchange_read": stats["internalNetworkInputDataSize"],
                "timing": {key: stats[key] for key in ("createTime", "firstStartTime", "endTime", "elapsedTime",
                                                      "queuedTime", "totalScheduledTime", "totalCpuTime") if key in stats},
                "failure": failure.get("message"),
            })
    return {
        "query_id": query_id, "state": query["state"], "rows": rows, "row_count": row_count,
        "columns": [[c["name"], c["type"]] for c in columns],
        "error": page.get("error", {}).get("errorName"),
        "causes": causes, "stages": sorted(stages, key=lambda stage: stage["id"]),
        "tasks": sorted(tasks, key=lambda task: task["id"]),
        "final_query_info": query["finalQueryInfo"],
        "peak_user_memory": query["queryStats"]["peakUserMemoryReservation"],
        "peak_total_memory": query["queryStats"]["peakTotalMemoryReservation"],
        "coordinator_elapsed_ms": elapsed_ms(query["queryStats"]["elapsedTime"]),
        "query_times": {key: query["queryStats"].get(key)
                        for key in ("createTime", "executionStartTime", "endTime")},
        "client_wall_ms": client_wall_ms,
        "worker_cpu_seconds": worker_cpu,
    }


def summarize_fragment(plan):
    """递归提取 Fragment 节点、分区和输出类型，供路由断言使用。"""
    nodes = []

    def visit(node):
        """递归遍历 Fragment JSON，把计划节点和关键分发字段追加到 nodes。"""
        if isinstance(node, dict):
            if "@type" in node and "id" in node:
                entry = {"id": node["id"], "type": node["@type"]}
                for key in ("type", "distributionType", "exchangeType", "step", "sourceFragmentIds"):
                    if key in node:
                        entry[key if key != "type" else "operator_type"] = node[key]
                nodes.append(entry)
            for child in node.values():
                visit(child)
        elif isinstance(node, list):
            for child in node:
                visit(child)

    visit(plan["root"])
    scheme = plan["outputPartitioningScheme"]
    return {
        "fragment": plan["id"], "partitioning": plan["partitioning"]["connectorHandle"],
        "output_partitioning": scheme["partitioning"]["handle"]["connectorHandle"],
        "output_types": [symbol["type"] for symbol in scheme["outputLayout"]],
        "nodes": nodes,
    }


def source_queries(ref, checkout, scale):
    """从固定 Trino Git 对象读取 TPC-H SQL，并替换测试参数。"""
    for index in range(1, 23):
        name = f"q{index:02}"
        template = subprocess.check_output(["git", "-C", str(checkout), "show",
                                            f"{ref}:{SQL_ROOT}/{name}.sql"])
        sql = template.decode().replace("${database}", "lake").replace("${schema}", "tpch")
        sql = sql.replace("${prefix}", "").replace("${scale}", scale).strip()
        if sql.endswith(";"):
            sql = sql[:-1].rstrip()
        if "${" in sql:
            raise ValueError(f"{name}: 存在未绑定的 TPC-H 参数")
        yield name, hashlib.sha256(template).hexdigest(), sql


def make_fixture(endpoint, source_schema, *, write_timeout=QUERY_RUN_LIMIT_SECONDS):
    """创建 TPC-H Iceberg 测试数据、快照和对账所需布局。"""
    execute(endpoint, "CREATE SCHEMA lake.tpch")
    result = {}
    session = f"query_max_run_time={write_timeout}s"
    for table in TABLES:
        source = f"tpch.{source_schema}.{table}"
        # 两次写入生成独立文件，让 Coordinator 可以把扫描分给两个 Worker。
        even = " WHERE orderkey % 2 = 0" if table == "lineitem" else ""
        execute(endpoint, f"CREATE TABLE lake.tpch.{table} WITH (format='PARQUET', format_version=2) "
                          f"AS SELECT * FROM {source}{even}", session, timeout_seconds=write_timeout + 15)
        if table == "lineitem":
            execute(endpoint, f"INSERT INTO lake.tpch.{table} SELECT * FROM {source} WHERE orderkey % 2 <> 0",
                    session, timeout_seconds=write_timeout + 15)
        _, snapshots = execute(endpoint, f'SELECT snapshot_id FROM lake.tpch."{table}$snapshots" '
                                         "ORDER BY committed_at DESC LIMIT 1")
        _, files = execute(endpoint, f'SELECT count(*), sum(record_count), sum(file_size_in_bytes) '
                                     f'FROM lake.tpch."{table}$files" WHERE content = 0')
        if len(snapshots) != 1 or not files[0][1]:
            raise RuntimeError(f"{table}: 需要包含数据的 Iceberg 快照")
        if table == "lineitem" and files[0][0] < 2:
            raise RuntimeError("lineitem 至少需要两个独立输入文件")
        result[table] = dict(zip(("files", "rows", "parquet_bytes"), files[0]), snapshot=snapshots[0][0])
        print(f"{table}: {result[table]['rows']} 行", flush=True)
    return result


def verify_fixture(endpoint, fixture, *, evidence_path=None):
    """逐表校验快照，全部通过后在测试服务清理前保存读回证据。"""
    readback = {}
    for table, dataset in fixture.items():
        query_id, after = execute(endpoint, f'SELECT snapshot_id FROM lake.tpch."{table}$snapshots" '
                                            "ORDER BY committed_at DESC LIMIT 1")
        if after != [[dataset["snapshot"]]]:
            raise RuntimeError(f"{table}: 对照期间 Iceberg 快照变化 ({query_id})")
        readback[table] = {"query_id": query_id, "expected_snapshot": dataset["snapshot"], "snapshots": after}
    if evidence_path is not None:
        write_json(evidence_path, {"tables": readback})


def check_execution(result, expected_nodes):
    """要求所有数据 Stage 完成且每个 Task 都落在指定的 Worker 集合。"""
    if result["state"] != "FINISHED":
        return "FAIL_NATIVE" if expected_nodes == NATIVE_NODES else "FAIL_JAVA_BASELINE"
    if not result["final_query_info"]:
        return "FAIL_EVIDENCE"
    stages = [stage for stage in result["stages"] if not stage["coordinator_only"]]
    data_stages = {stage["id"] for stage in stages}
    tasks = [t for t in result["tasks"] if t["stage"] in data_stages]
    if (not data_stages or any(stage["state"] != "FINISHED" for stage in stages)
            or {t["stage"] for t in tasks} != data_stages
            or any(t["node"] not in expected_nodes or t["state"] != "FINISHED" for t in tasks)):
        return "FAIL_ROUTE"
    return "PASS"


def compare_execution(java, native, *, expected_nodes=NATIVE_NODES):
    """检查参考结果是否可用，再核对本次执行的终态和路由。"""
    if java["state"] != "FINISHED":
        return "FAIL_JAVA_BASELINE"
    if not java["final_query_info"]:
        return "FAIL_EVIDENCE"
    return check_execution(native, expected_nodes)


def compare(java, native, *, expected_nodes=NATIVE_NODES):
    """按多重集、顺序或字段合同比较两侧查询结果。"""
    status = compare_execution(java, native, expected_nodes=expected_nodes)
    if status != "PASS":
        return status
    java_rows = list(map(json.dumps, java["rows"]))
    native_rows = list(map(json.dumps, native["rows"]))
    return "PASS" if java["columns"] == native["columns"] and java_rows == native_rows else "FAIL_RESULT"


def compare_probe(java, native, java_path, native_path, *, ordered, expected_rows):
    """执行单项探针并核对结果、任务落点和证据文件。"""
    status = compare_execution(java, native)
    if status != "PASS":
        return status
    if java["columns"] != native["columns"] or java["row_count"] != expected_rows or native["row_count"] != expected_rows:
        return "FAIL_RESULT"
    if not ordered:
        for path in (java_path, native_path):
            subprocess.run(["sort", "--parallel=1", "--buffer-size=64M", "--temporary-directory", str(path.parent),
                            "--output", str(path), str(path)], env=dict(os.environ, LC_ALL="C"), check=True)
    return "PASS" if filecmp.cmp(java_path, native_path, shallow=False) else "FAIL_RESULT"


def run_probes(java_endpoint, native_endpoint, fixture, root, capture_fragments, time_limit):
    """依次运行投影、排序或类型探针并汇总失败项。"""
    probes = [
        ("date_decimal", "SELECT shipdate, extendedprice, discount FROM lake.tpch.lineitem", "lineitem", False),
        ("integer_decimal", "SELECT size, retailprice FROM lake.tpch.part", "part", False),
        ("distributed_order", "SELECT shipmode, shipdate, extendedprice FROM lake.tpch.lineitem "
                              "ORDER BY shipmode ASC NULLS LAST, shipdate DESC NULLS FIRST, extendedprice", "lineitem", True),
    ]
    results = []
    for name, sql, table, ordered in probes:
        java_fragments = {} if capture_fragments and ordered else None
        native_fragments = {} if capture_fragments and ordered else None
        record = {"case": name, "sql": sql, "java_query_id": None, "native_query_id": None}
        engine = "java"
        try:
            with TemporaryDirectory(prefix=f"{name}-", dir=root) as directory:
                java_path, native_path = (Path(directory) / f"{label}.jsonl" for label in ("java", "native"))
                with java_path.open("w", encoding="ascii") as output:
                    java = run_sql(java_endpoint, sql, java_fragments, row_output=output, time_limit=time_limit)
                record["java_query_id"] = java["query_id"]
                engine = "native"
                with native_path.open("w", encoding="ascii") as output:
                    native = run_sql(native_endpoint, sql, native_fragments, row_output=output, time_limit=time_limit)
                status = compare_probe(java, native, java_path, native_path, ordered=ordered,
                                       expected_rows=fixture[table]["rows"])
            if native_fragments is not None:
                write_json(root / f"{name}-fragments.json", {"java": java_fragments, "native": native_fragments})
            record.update(status=status, columns=java["columns"], native_query_id=native["query_id"],
                          row_count=java["row_count"], native_row_count=native["row_count"],
                          java_error=java["error"], native_error=native["error"], java_causes=java["causes"],
                          native_stages=native["stages"], native_tasks=native["tasks"], native_causes=native["causes"])
        except ResultPageTimeout as error:
            record.update(status="FAIL_CLIENT_TIMEOUT", timeout_engine=engine)
            record[f"{engine}_query_id"] = error.query_id
        with (root / "probe-progress.jsonl").open("a") as progress:
            progress.write(json.dumps(record, ensure_ascii=False) + "\n")
        results.append(record)
        suffix = f" ({record['native_row_count']} XDuckDB 行)" if "native_row_count" in record else ""
        print(f"{name}: {record['status']}{suffix}", flush=True)
    return results


def write_json(path, data):
    """写入 JSON 证据，并保留可读缩进和换行。"""
    with path.open("x") as output:
        json.dump(data, output, ensure_ascii=False, indent=2)
        output.write("\n")


def worker_task_request(task, ports, token):
    """构造发给 Native Worker 的 TaskUpdate 请求和固定 split。"""
    port, task_id = ports[task["node"]], task["id"]
    if not re.fullmatch(r"[a-z0-9_.-]+", task_id):
        raise ValueError("Invalid Task ID in QueryInfo")
    return Request(f"http://127.0.0.1:{port}/v1/task/{task_id}", headers={"X-Trino-Internal-Bearer": token})


def exchange_timing_readback(request, task, query_tasks):
    """独立读取终态 Task 的 Exchange timing，校验身份、时间单调性、ACK 字节和输入边计数合同。"""
    edge_request = Request(request.full_url + "/exchange-timing", headers=dict(request.header_items()))
    with urlopen(edge_request, timeout=5) as response:
        record = json.load(response)
    if (record["task_id"], record["node_id"]) != (task["id"], task["node"]):
        raise ValueError("Exchange timing does not match the terminal Task")

    if "duckdb_work" in record:
        work = record["duckdb_work"]
        fields = ("remote_pages_decoded", "input_rows", "page_framing_ns", "page_decode_ns", "input_chunk_ns", "join_step_ns")
        if not isinstance(work, dict) or any(type(work.get(key)) is not int or work[key] < 0 for key in fields):
            raise ValueError("Invalid DuckDB work counters")

    def valid_time(value):
        """判断时间字段是否为 None 或非负整数，用于校验 Exchange timing 顺序。"""
        return value is None or (type(value) is int and value >= 0)

    first_output, partitions = record["first_output_ns"], record["partition_first_output_ns"]
    if not isinstance(partitions, list) or len(partitions) > 32 or \
            not all(valid_time(value) for value in [first_output, *partitions]):
        raise ValueError("Invalid exchange output timing")
    published = [value for value in partitions if value is not None]
    if partitions and first_output != min(published, default=None):
        raise ValueError("First output differs from the earliest fixed partition")

    acknowledgements = record["partition_acknowledgements"]
    if not isinstance(acknowledgements, list) or len(acknowledgements) != len(partitions):
        raise ValueError("Invalid exchange acknowledgement partition count")
    for published_at, ack in zip(partitions, acknowledgements):
        size, first, last = ack["bytes"], ack["first_ns"], ack["last_ns"]
        if (type(size) is not int or size < 0 or not all(valid_time(value) for value in (first, last)) or
                (size == 0 and (first is not None or last is not None)) or
                (size > 0 and (published_at is None or first is None or last is None or
                               not published_at <= first <= last))):
            raise ValueError("Invalid exchange acknowledgement timing")

    inputs, truncated = record["inputs"], record["inputs_truncated"]
    if type(truncated) is not bool or not isinstance(inputs, list) or len(inputs) > 16 or (truncated and len(inputs) != 16):
        raise ValueError("Invalid exchange input timing count")
    seen = set()
    for edge in inputs:
        producer, buffer = edge["producer"], edge["buffer"]
        if producer not in query_tasks or type(buffer) is not int or not 0 <= buffer < 32 or (producer, buffer) in seen:
            raise ValueError("Invalid exchange timing producer or buffer")
        seen.add((producer, buffer))
        available, request_time, first_response, first_input, last_input, eos = (
            edge[key] for key in ("available_ns", "first_request_ns", "first_response_ns",
                                  "first_input_ns", "last_input_ns", "eos_ns"))
        sequence = [available, request_time, first_response, first_input, last_input, eos]
        if available is None or not all(valid_time(value) for value in sequence):
            raise ValueError("Invalid exchange input timestamps")
        present = [value for value in sequence if value is not None]
        if present != sorted(present) or (request_time is None and len(present) != 1) or \
                len({first_response is None, first_input is None, last_input is None}) != 1:
            raise ValueError("Exchange input timestamps are inconsistent")
        size, pages = edge["accepted_bytes"], edge["accepted_pages"]
        if (type(size) is not int or type(pages) is not int or
                not (0 <= pages <= size) or (size == 0) != (pages == 0) or (pages == 0) != (first_input is None)):
            raise ValueError("Invalid accepted exchange pages")
    return record


def task_timing_readback(native, ports, *, include_exchange=False):
    """用内部 JWT 读取每个数据 Task 的 XDuckDB timing 头，校验字段非负、时间顺序和终态身份。"""
    token = worker_task_token()
    stages = {stage["id"] for stage in native["stages"] if not stage["coordinator_only"]}
    query_tasks = {task["id"] for task in native["tasks"]}
    timing = {}
    for task in native["tasks"]:
        if task["stage"] not in stages:
            continue
        request = worker_task_request(task, ports, token)
        with urlopen(request, timeout=5) as response:
            info = json.load(response)["taskStatus"]
            if (info["taskId"], info["nodeId"], info["state"]) != (task["id"], task["node"], "FINISHED"):
                raise ValueError("Worker timing does not match the terminal Task")
            record = json.loads(response.headers["X-XDuckDB-Task-Timing"])
        for key in ("scan_ns", "partition_encode_ns", "output_blocked_ns", "fetch_ns",
                    "fetch_attempts", "fetch_empty", "fetch_retries"):
            if type(record[key]) is not int or record[key] < 0:
                raise ValueError("Invalid Worker timing counter")
        first, last = record["input_first_ns"], record["input_last_ns"]
        if (first, last) != (None, None) and not (type(first) is type(last) is int and 0 <= first <= last):
            raise ValueError("Invalid Worker input page times")
        if include_exchange:
            record["exchange"] = exchange_timing_readback(request, task, query_tasks)
        timing[task["id"]] = record
    if not timing:
        raise ValueError("No data Task timing was collected")
    return timing


def pipeline_readback(native, ports, modes, join_fragments, join_aggregation_fragments=(), join_input_fragments=()):
    # 独立读取 Worker 终态，原版 Coordinator 无需理解扩展响应头。
    """解析 QueryInfo 中的 Fragment 计划和 Worker 扩展头，核对 Scan、Final、Join 等专用执行路径标记。"""
    token = worker_task_token()
    stages = {}
    for stage in native["stages"]:
        nodes = (stage["plan"] or {}).get("nodes", [])
        types = {node["type"] for node in nodes}
        steps = {node.get("step") for node in nodes if node["type"] == "aggregation"}
        fragment = stage["id"].rsplit(".", 1)[-1]
        if fragment in join_fragments or fragment in join_aggregation_fragments or fragment in join_input_fragments:
            join_count = sum(node["type"] in {"join", "semiJoin"} for node in nodes)
            if join_count == 0:
                raise ValueError("指定 Fragment 未包含 Join")
            checks = []
            if fragment in join_fragments:
                checks.append(("join", join_count))
            if fragment in join_input_fragments:
                checks.append(("join_input_aggregation", join_count))
            if fragment in join_aggregation_fragments:
                checks.append(("join_aggregation", join_count))
            aggregate_count = sum(node["type"] == "aggregation" for node in nodes)
            if any(mode != "join" for mode, _ in checks) and not aggregate_count:
                raise ValueError("指定 Join Fragment 未包含聚合")
            stages[stage["id"]] = (checks, aggregate_count)
        elif "scan" in modes and "tableScan" in types and "PARTIAL" in steps:
            stages[stage["id"]] = ([("scan", None)], 0)
        elif "final" in modes and "remoteSource" in types and "FINAL" in steps:
            stages[stage["id"]] = ([("final", None)], 0)
    evidence = {mode: {} for mode in modes}
    for mode, fragments in (("join", join_fragments), ("join_aggregation", join_aggregation_fragments),
                            ("join_input_aggregation", join_input_fragments)):
        if fragments:
            evidence[mode] = {}
            observed = {stage.rsplit(".", 1)[-1] for stage, (checks, _) in stages.items()
                        if any(binding == mode for binding, _ in checks)}
            if observed != set(fragments):
                raise ValueError("指定 Join Fragment 未出现在实际计划中")
    for task in native["tasks"]:
        if task["stage"] not in stages:
            continue
        task_id = task["id"]
        with urlopen(worker_task_request(task, ports, token), timeout=5) as response:
            checks, aggregate_count = stages[task["stage"]]
            for mode, join_count in checks:
                if mode == "scan":
                    evidence[mode][task_id] = int(response.headers["X-XDuckDB-Scan-Aggregation-Splits"])
                    continue
                if mode == "final":
                    evidence[mode][task_id] = response.headers["X-XDuckDB-Final-Aggregation"] == "true"
                    continue
                count = int(response.headers["X-XDuckDB-Pipeline-Joins"])
                fused_aggregations = int(response.headers.get("X-XDuckDB-Pipeline-Aggregations", "0"))
                complete = count == join_count
                if mode == "join_aggregation":
                    complete &= (response.headers.get("X-XDuckDB-Join-Aggregation") == "true" and
                                 fused_aggregations == aggregate_count)
                elif mode == "join_input_aggregation":
                    complete &= (response.headers.get("X-XDuckDB-Join-Input-Aggregation") == "true" and
                                 0 < fused_aggregations <= aggregate_count)
                evidence[mode][task_id] = count if complete else 0
    return evidence


def run_cases(java_endpoint, native_endpoint, queries, root, *, java_nodes=JAVA_NODES, capture_fragments=False,
              required_scan_aggregation=(), required_final_aggregation=(), required_join_pipeline=(),
              required_join_aggregation=(), required_join_input_aggregation=(), native_ports=None,
              capture_task_timing=False, capture_exchange_timing=False):
    """依次运行 Java 和 Native TPC-H 用例，比较结果并回读计划或计时证据，将每案状态追加到 cases.jsonl。"""
    outcomes = Counter()
    with (root / "cases.jsonl").open("x", buffering=1) as evidence:
        for name, template_hash, sql in queries:
            java_fragments = {} if capture_fragments else None
            native_fragments = {} if capture_fragments else None
            result = {"case": name, "template_sha256": template_hash, "sql_sha256": hashlib.sha256(sql.encode()).hexdigest()}
            results = {}
            timeout_engine = None
            for engine, endpoint, fragments in (("java", java_endpoint, java_fragments),
                                                 ("native", native_endpoint, native_fragments)):
                try:
                    results[engine] = run_sql(endpoint, sql, fragments)
                except ResultPageTimeout as error:
                    results[engine] = {"state": "UNKNOWN", "query_id": error.query_id}
                    timeout_engine = engine
                    print(f"{name}: FAIL_CLIENT_TIMEOUT ({engine} {error.query_id})", flush=True)
                    break
            if timeout_engine is not None:
                results.setdefault("native", {"state": "NOT_RUN"})
                evidence.write(json.dumps({**result, **results, "status": "FAIL_CLIENT_TIMEOUT",
                                           "timeout_engine": timeout_engine}, ensure_ascii=False) + "\n")
                outcomes["FAIL_CLIENT_TIMEOUT"] += 1
                continue
            java, native = results["java"], results["native"]
            status = check_execution(java, java_nodes)
            if status == "PASS":
                status = compare(java, native)
            modes = [mode for mode, selected in (("scan", required_scan_aggregation),
                                                  ("final", required_final_aggregation)) if name in selected]
            join_fragments = {fragment for case, fragment in required_join_pipeline if case == name}
            join_aggregation = {fragment for case, fragment in required_join_aggregation if case == name}
            join_inputs = {fragment for case, fragment in required_join_input_aggregation if case == name}
            if (modes or join_fragments or join_aggregation or join_inputs) and status == "PASS":
                try:
                    readback = pipeline_readback(native, native_ports, modes, join_fragments - join_aggregation,
                                                 join_aggregation, join_inputs)
                    for mode, key in (("scan", "scan_aggregation_splits"), ("final", "final_aggregation_tasks"),
                                      ("join", "pipeline_join_tasks"), ("join_aggregation", "pipeline_join_aggregation_tasks"),
                                      ("join_input_aggregation", "pipeline_join_input_aggregation_tasks")):
                        if mode in readback:
                            native[key] = readback[mode]
                    if any(not tasks or not all(tasks.values()) for tasks in readback.values()):
                        status = "FAIL_ENGINE_PATH"
                except (OSError, KeyError, ValueError) as error:
                    status = "FAIL_EVIDENCE"
                    native["pipeline_readback_error"] = type(error).__name__
            if (capture_task_timing or capture_exchange_timing) and status == "PASS":
                try:
                    native["task_timing"] = task_timing_readback(
                        native, native_ports, include_exchange=capture_exchange_timing)
                except (OSError, KeyError, TypeError, ValueError) as error:
                    status = "FAIL_EVIDENCE"
                    native["task_timing_error"] = type(error).__name__
            outcomes[status] += 1
            evidence.write(json.dumps({**result, "status": status, **results}, ensure_ascii=False) + "\n")
            if capture_fragments:
                write_json(root / f"{name}-fragments.json", {"java": java_fragments, "native": native_fragments})
            print(f"{name}: {status} (Java {java['state']}, XDuckDB {native['state']})", flush=True)
    return outcomes


def compact_result(result):
    """移除全量 rows，保留行数和规范化行集 SHA256，使证据可审计且不重复保存大规模结果。"""
    return {
        **{key: value for key, value in result.items() if key != "rows"},
        "row_count": len(result["rows"]),
        "rows_sha256": hashlib.sha256(json.dumps(result["rows"]).encode()).hexdigest(),
    }


def check_query_memory(java_endpoint, native_endpoint, native_ports, queries, root):
    """运行全局和 per-node 限额及并发控制查询，核对双方错误、路由、控制查询正确性和 Worker 内存余额释放。"""
    reference = {case["case"]: case["java"] for case in
                 map(json.loads, (root / "cases.jsonl").read_text().splitlines())}
    control_sql = next(sql for name, _, sql in queries if name == "q06")

    def completed_with_reference(name, result):
        """判断结果是否终态成功，且列和逐行 JSON 与参考结果完全一致。"""
        expected = reference[name]
        return (result["final_query_info"] and result["state"] == "FINISHED" and result["error"] is None
                and result["columns"] == expected["columns"]
                and list(map(json.dumps, result["rows"])) == list(map(json.dumps, expected["rows"])))

    def run_limits(names, session, expected_error):
        """执行指定限额用例，收集 Java/Native 证据并校验错误、路由和并发隔离。"""
        results = {}
        # 原版 Coordinator 每秒检查运行中查询。完整返回的短查询可在两次检查间结束。
        sampled = expected_error == "EXCEEDED_GLOBAL_MEMORY_LIMIT"
        attempts = 4 if sampled else 1
        for name, template, sql in queries:
            if name not in names:
                continue
            java_history, native_history = [], []
            for _ in range(attempts):
                java = run_sql(java_endpoint, sql, time_limit=45, session_properties=session)
                if not sampled or not completed_with_reference(name, java):
                    break
                java_history.append(compact_result(java))
            for _ in range(attempts):
                # 同时提交正常限额的 Q6，核实一个查询的取消不会污染另一个查询。
                gate = Barrier(2)

                def native_query(statement, properties):
                    """在并发栅栏释放后提交 Native SQL，使限额查询与控制查询同时进入 Worker。"""
                    gate.wait()
                    return run_sql(native_endpoint, statement, time_limit=45, session_properties=properties)

                with ThreadPoolExecutor(max_workers=2) as pool:
                    limited = pool.submit(native_query, sql, session)
                    control = pool.submit(native_query, control_sql, ())
                    native, normal = limited.result(), control.result()
                control_status = compare(reference["q06"], normal)
                if (not sampled or control_status != "PASS" or
                        not completed_with_reference(name, native) or compare(reference[name], native) != "PASS"):
                    break
                native_history.append({"native": compact_result(native), "concurrent_q06": compact_result(normal)})
            data_stages = {stage["id"] for stage in native["stages"] if not stage["coordinator_only"]}
            data_tasks = [task for task in native["tasks"] if task["stage"] in data_stages]
            data_nodes = {task["node"] for task in data_tasks}
            expected_failure = all(
                result["final_query_info"] and result["state"] == "FAILED" and result["error"] == expected_error
                for result in (java, native)
            )
            if sampled:
                routed = data_nodes == NATIVE_NODES
            else:
                routed = data_nodes <= NATIVE_NODES and any(
                    task["state"] == "FAILED" and (task["failure"] or "").startswith("Query exceeded its per-node")
                    for task in data_tasks
                )
            passed = expected_failure and routed and control_status == "PASS"
            results[name] = {
                "template_sha256": template, "java": compact_result(java), "native": compact_result(native),
                "concurrent_q06": compact_result(normal), "control_status": control_status,
                "java_completed_before_limit_error": java_history,
                "native_completed_before_limit_error": native_history,
                "status": "PASS" if passed else "FAIL",
            }
            print(f"{name} {expected_error}: {results[name]['status']} "
                  f"(Java {java['error']}, XDuckDB {native['error']})", flush=True)
        return results

    global_limit = ("query_max_memory=1MB", "query_max_memory_per_node=1GB")
    node_limit = ("query_max_memory=1GB", "query_max_memory_per_node=1MB")
    results = run_limits(("q09", "q21"), global_limit, "EXCEEDED_GLOBAL_MEMORY_LIMIT")
    per_node = run_limits(("q09", "q18", "q21"), node_limit, "EXCEEDED_LOCAL_MEMORY_LIMIT")

    deadline = time.monotonic() + 10
    while True:
        token = worker_task_token()
        balances = {}
        for node, port in native_ports.items():
            request = Request(f"http://127.0.0.1:{port}/v1/memory", headers={"X-Trino-Internal-Bearer": token})
            with urlopen(request, timeout=5) as response:
                pool = json.load(response)["pool"]
            balances[node] = {key: pool[key] for key in ("reservedBytes", "queryMemoryReservations",
                                                           "taskMemoryReservations")}
        released = all(not any(balance.values()) for balance in balances.values())
        if released or time.monotonic() >= deadline:
            break
        time.sleep(0.1)
    passed = released and all(case["status"] == "PASS" for case in (*results.values(), *per_node.values()))
    write_json(root / "query-memory.json", {
        "session": list(global_limit), "cases": results,
        "per_node": {"session": list(node_limit), "cases": per_node}, "balances_after_queries": balances,
        "status": "PASS" if passed else "FAIL",
    })
    return "PASS" if passed else "FAIL"


def http_queue_rejections(ports):
    """分别读取两台 Worker 在 HTTP 路由前拒绝的连接数，兼容尚未导出计数的对照版本。"""
    token = worker_task_token()
    counts = {}
    for node, port in ports.items():
        request = Request(f"http://127.0.0.1:{port}/v1/xduckdb/metrics", headers={"X-Trino-Internal-Bearer": token})
        with urlopen(request, timeout=5) as response:
            counts[node] = json.load(response).get("http_queue_rejections")
    return counts


def concurrent_queries(endpoint, pids, queries, root, levels, rounds, *, topology="native", ports=None):
    """按并发等级和轮次执行 TPC-H，记录每批状态、延迟、CPU、RSS 和逐查询证据，负载结束后运行恢复查询。"""
    reference = {case["case"]: case["java"] for case in
                 map(json.loads, (root / "cases.jsonl").read_text().splitlines())}
    outcomes = Counter()
    batches = []
    before = http_queue_rejections(ports) if ports else {}
    prefix = {"java": "java-", "native": "", "baseline": "baseline-"}[topology]
    engine = "java" if topology == "java" else "native"
    nodes = JAVA_NODES if engine == "java" else NATIVE_NODES
    concurrent_file = prefix + "concurrent.jsonl"
    recovery_file = prefix + "post-load.json"
    with (root / concurrent_file).open("x", buffering=1) as evidence:
        for level in levels:
            with ThreadPoolExecutor(max_workers=level) as pool:
                for index in range(rounds):
                    cases = [queries[(index * level + slot) % len(queries)] for slot in range(level)]
                    gate = Barrier(level)

                    def execute_case(case):
                        """在并发栅栏后执行一个 TPC-H 用例，分类客户端错误并生成紧凑结果证据。"""
                        name, _, sql = case
                        gate.wait()
                        started = time.monotonic_ns()
                        try:
                            result = run_sql(endpoint, sql)
                        except OSError as error:
                            return {"case": name, "status": "FAIL_CLIENT", "error": str(error),
                                    "client_start_ns": started, "client_end_ns": time.monotonic_ns()}
                        return {"case": name, "status": compare(reference[name], result, expected_nodes=nodes),
                                "client_start_ns": started, "client_end_ns": time.monotonic_ns(),
                                engine: compact_result(result)}

                    cpu_start = process_cpu(pids)
                    started = time.monotonic()
                    results = list(pool.map(execute_case, cases))
                    batch_counts = Counter(result["status"] for result in results)
                    for slot, result in enumerate(results):
                        evidence.write(json.dumps({"concurrency": level, "batch": index + 1, "slot": slot, **result},
                                                  ensure_ascii=False) + "\n")
                    outcomes.update(batch_counts)
                    batches.append({"concurrency": level, "batch": index + 1, "counts": dict(batch_counts),
                                    "wall_seconds": time.monotonic() - started,
                                    "worker_cpu_seconds": process_cpu(pids) - cpu_start,
                                    "worker_peak_rss_kib": process_memory(pids)})
                    print(f"并发 {level}，第 {index + 1}/{rounds} 批：{dict(batch_counts)}", flush=True)
    after = http_queue_rejections(ports) if ports else {}
    name, _, sql = next((case for case in queries if case[0] == "q06"), queries[0])
    recovery = run_sql(endpoint, sql)
    recovery_status = compare(reference[name], recovery, expected_nodes=nodes)
    write_json(root / recovery_file, {"case": name, "status": recovery_status, engine: compact_result(recovery)})
    print(f"并发结束后的 {name}：{recovery_status}", flush=True)
    return {
        "counts": dict(outcomes), "batches": batches, "post_load": recovery_status,
        "http_queue_rejections": {"before": before, "after": after},
        "sha256": {name: sha256(root / name) for name in (concurrent_file, recovery_file)},
    }


def paired_queries(topologies, name, sql, warmups, samples, evidence):
    """交替拓扑顺序执行预热和样本，逐次比较 Java 与 Native 结果，输出有效样本数、失败项和性能分位摘要。"""
    trials = []
    failures = Counter()
    engines = tuple(topologies)
    for index in range(warmups + samples):
        offset = index % len(engines)
        order = engines[offset:] + engines[:offset]
        results = {}
        for engine in order:
            endpoint, pids = topologies[engine]
            results[engine] = run_sql(endpoint, sql, pids=pids)
        statuses = {engine: compare(results["java"], results[engine]) for engine in ("baseline", "native")}
        statuses["java"] = check_execution(results["java"], JAVA_NODES)
        trial = {
            "case": name, "warmup": index < warmups, "order": order,
            "status": statuses,
            "results": {engine: compact_result(result) for engine, result in results.items()},
        }
        evidence.write(json.dumps(trial, ensure_ascii=False) + "\n")
        if set(statuses.values()) != {"PASS"}:
            failures.update(f"{engine}:{status}" for engine, status in statuses.items() if status != "PASS")
            print(f"{name}: same-snapshot Worker comparison failed: {statuses}", flush=True)
            continue
        if index >= warmups:
            trials.append(trial)
    summary = {
        engine: {
            key: statistics.median(trial["results"][engine][key] for trial in trials)
            for key in ("coordinator_elapsed_ms", "client_wall_ms", "worker_cpu_seconds")
        }
        for engine in engines
    } if len(trials) == samples and not failures else {}
    return {"valid_measured_samples": len(trials), "failures": dict(failures), "summary": summary}


def main():
    """解析 TPC-H 规模、路由要求、并发、内存和证据参数，执行查询矩阵并在正确性、路由或时序 Gate 失败时非零退出。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trino-server", type=Path, required=True)
    parser.add_argument("--trino-source", type=Path, required=True, help="含官方 484 提交及公开 TPC-H SQL 的 Git 仓库")
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--duckdb-library-sha256", help="两台候选 Worker 实际加载的 DuckDB 动态库 SHA256")
    parser.add_argument("--output-dir", type=Path, required=True, help="本次测试尚未创建的输出目录")
    parser.add_argument("--source-schema", default="tiny", help="Trino TPC-H 生成器的 tiny、sf1 等 schema")
    parser.add_argument("--fixture-timeout-seconds", type=int, default=QUERY_RUN_LIMIT_SECONDS,
                        help="生成 Iceberg fixture 时每次写入的查询时限")
    parser.add_argument("--java-node-ready-timeout-seconds", type=int, default=120,
                        help="等待两台 Java Worker 注册并稳定 active 的最长时间")
    parser.add_argument("--probe-timeout-seconds", type=int, default=QUERY_RUN_LIMIT_SECONDS,
                        help="全量扫描和排序探针每侧的查询时限")
    parser.add_argument("--java-worker-heap-mib", type=int, default=1024,
                        help="两台 Java 对照 Worker 各自的最大堆大小（MiB）")
    parser.add_argument("--java-spill", action="store_true", help="允许 Java 对照把受支持的算子状态溢写到本地")
    parser.add_argument("--query", action="append", choices=[f"q{i:02}" for i in range(1, 23)],
                        help="聚焦指定查询，可重复。默认运行 Q1–Q22")
    parser.add_argument("--capture-fragments", action="store_true", help="在私有运行目录保存实际 PlanFragment")
    parser.add_argument("--capture-task-timing", action="store_true", help="从已结束的 XDuckDB 数据 Task 读回有界计时")
    parser.add_argument("--capture-exchange-timing", action="store_true", help="附带终态 Task 的分区输出与上游取页时序")
    parser.add_argument("--check-query-memory", action="store_true",
                        help="SF1 上核对 Q9、Q18、Q21 的全局或每节点限额、并发 Q6 和 Worker 余额回收")
    parser.add_argument("--require-scan-aggregation", action="append", default=[],
                        choices=[f"q{i:02}" for i in range(1, 23)],
                        help="验证指定查询的扫描聚合 Task 确实完成 DuckDB pipeline split")
    parser.add_argument("--require-final-aggregation", action="append", default=[],
                        choices=[f"q{i:02}" for i in range(1, 23)],
                        help="验证指定查询的 RemoteSource FINAL Task 确实完成 DuckDB pipeline")
    parser.add_argument("--require-join-pipeline", action="append", default=[], metavar="QUERY:FRAGMENT",
                        help="验证指定查询和 Fragment 的所有 Task 都由同一个 DuckDB pipeline 完成 Join")
    parser.add_argument("--require-join-aggregation", action="append", default=[], metavar="QUERY:FRAGMENT",
                        help="验证指定查询和 Fragment 的所有 Task 在一个 DuckDB pipeline 中完成 Join 和 PARTIAL 聚合")
    parser.add_argument("--require-join-input-aggregation", action="append", default=[], metavar="QUERY:FRAGMENT",
                        help="验收指定 Fragment 的所有 Join Task 在 DuckDB pipeline 内完成输入聚合")
    parser.add_argument("--seaweedfs", type=Path, help="公开 SeaweedFS 4.57 weed，启用 REST Catalog 和 S3")
    parser.add_argument("--httpfs", type=Path, help="与 DuckDB v2.0.0 匹配的公开 httpfs 扩展")
    parser.add_argument("--baseline-worker", type=Path, help="对比用 XDuckDB 二进制，读取本轮同一快照")
    parser.add_argument("--baseline-duckdb-library-sha256", help="两台对照 Worker 实际加载的 DuckDB 动态库 SHA256")
    parser.add_argument("--baseline-threads", type=int, nargs=2, metavar=("DUCKDB", "COMPUTE"),
                        help="指定对照 Worker 的两组线程数，并在同一快照回放候选并发负载")
    parser.add_argument("--baseline-disable-join-pipeline", action="store_true",
                        help="仅在对照 XDuckDB 上关闭 Join pipeline")
    parser.add_argument("--compare-query", action="append", choices=[f"q{i:02}" for i in range(1, 23)],
                        help="重复比较的 SQL，可多次指定。默认比较所选的全部查询")
    parser.add_argument("--warmups", type=int, default=1, help="配对比较中每条查询每个拓扑的预热轮数")
    parser.add_argument("--samples", type=int, default=3, help="配对比较中每条查询每个拓扑的测量轮数")
    parser.add_argument("--java-concurrency", action="store_true", help="对 Java Worker 重放相同并发批次")
    parser.add_argument("--worker-extra-cpus", type=int, nargs=2, help="分别给两个 Worker 增加一个不同的逻辑核")
    parser.add_argument("--cpus", type=int, nargs=4, metavar="CPU",
                        help="配对比较时依次给 Coordinator、客户端、两台 Worker 绑定 CPU")
    parser.add_argument("--concurrency", type=int, action="append", choices=range(2, 17),
                        help="串行对账后再执行指定并发档，可重复指定不同档位")
    parser.add_argument("--concurrent-rounds", type=int, default=1, help="每个并发档执行的批数")
    args = parser.parse_args()
    if min(args.fixture_timeout_seconds, args.probe_timeout_seconds) < 1:
        parser.error("fixture 与探针的查询时限必须为正整数")
    if args.java_worker_heap_mib < 512:
        parser.error("--java-worker-heap-mib 必须至少为 512")
    if args.warmups < 0 or args.samples < 1:
        parser.error("--warmups 必须非负，--samples 必须为正")
    if args.java_concurrency and not args.concurrency:
        parser.error("--java-concurrency 需要 --concurrency")
    if args.worker_extra_cpus and (not args.cpus or len(set(args.cpus + args.worker_extra_cpus)) != 6
                                   or not set(args.worker_extra_cpus) <= os.sched_getaffinity(0)):
        parser.error("--worker-extra-cpus 需要 --cpus 和两个互不重叠的可用核")
    if args.cpus and (len(set(args.cpus)) != 4 or not set(args.cpus) <= os.sched_getaffinity(0)):
        parser.error("--cpus 需要四个不同且当前进程允许使用的 CPU")
    if args.compare_query and not args.baseline_worker:
        parser.error("--compare-query 需要 --baseline-worker")
    if args.baseline_duckdb_library_sha256 is not None and not args.baseline_worker:
        parser.error("--baseline-duckdb-library-sha256 需要 --baseline-worker")
    for option, digest in (("--duckdb-library-sha256", args.duckdb_library_sha256),
                           ("--baseline-duckdb-library-sha256", args.baseline_duckdb_library_sha256)):
        if digest is not None and not re.fullmatch(r"[0-9a-f]{64}", digest):
            parser.error(f"{option} 需要 64 个小写十六进制字符")
    baseline_env = {}
    if args.baseline_threads:
        if not args.baseline_worker or not all(1 <= n <= 64 for n in args.baseline_threads):
            parser.error("--baseline-threads 需要对照 Worker 和两个 1 到 64 的线程数")
        baseline_env.update(XDUCKDB_DUCKDB_THREADS=str(args.baseline_threads[0]),
                            XDUCKDB_COMPUTE_THREADS=str(args.baseline_threads[1]))
    if args.baseline_disable_join_pipeline:
        baseline_env["XDUCKDB_JOIN_PIPELINE"] = "false"
    if args.baseline_disable_join_pipeline and (not args.baseline_worker or os.environ.get("XDUCKDB_JOIN_PIPELINE") != "true"):
        parser.error("--baseline-disable-join-pipeline 需要指定对照 Worker 并对候选开启 Join pipeline")
    if args.concurrent_rounds < 1 or (args.concurrent_rounds != 1 and not args.concurrency):
        parser.error("--concurrent-rounds 必须为正，多批需要指定 --concurrency")
    if args.concurrency and len(set(args.concurrency)) != len(args.concurrency):
        parser.error("--concurrency 档位不能重复")
    if not re.fullmatch(r"(?:tiny|sf[1-9][0-9]*)", args.source_schema):
        parser.error("TPC-H 生成器 schema 必须为 tiny 或 sf<正整数>")
    server, worker, root = args.trino_server.resolve(), args.worker.resolve(), args.output_dir.resolve()
    launcher = server / "bin" / "launcher"
    iceberg = server / "plugin" / "iceberg"
    if not os.access(launcher, os.X_OK) or not os.access(worker, os.X_OK):
        parser.error("需要可执行的 Trino launcher 与 XDuckDB Worker")
    baseline_worker = args.baseline_worker.resolve() if args.baseline_worker else None
    if baseline_worker and not os.access(baseline_worker, os.X_OK):
        parser.error("--baseline-worker 必须可执行")
    if not (iceberg / "trino-iceberg-484.jar").is_file():
        parser.error("需要 Trino 484 Iceberg plugin")
    if bool(args.seaweedfs) != bool(args.httpfs):
        parser.error("REST/S3 需要同时提供 --seaweedfs 和 --httpfs")
    if args.seaweedfs:
        if not os.access(args.seaweedfs, os.X_OK) or not args.httpfs.is_file():
            parser.error("需要可执行的 weed 和有效 httpfs 扩展")
    elif not list(iceberg.glob("sqlite-jdbc-*.jar")):
        parser.error("JDBC/SQLite Catalog 需要公开的 sqlite-jdbc JAR")
    scale = "0.01" if args.source_schema == "tiny" else args.source_schema[2:]
    queries = list(source_queries(TRINO_484, args.trino_source.resolve(), scale))
    if args.query:
        queries = [entry for entry in queries if entry[0] in args.query]
    if args.check_query_memory and (args.source_schema != "sf1" or
                                    not {"q06", "q09", "q18", "q21"} <= {case[0] for case in queries}):
        parser.error("--check-query-memory 需要 SF1 和 Q6、Q9、Q18、Q21")
    if not set(args.require_scan_aggregation) <= {name for name, _, _ in queries}:
        parser.error("--require-scan-aggregation 需要指定本轮执行的查询")
    if not set(args.require_final_aggregation) <= {name for name, _, _ in queries}:
        parser.error("--require-final-aggregation 需要指定本轮执行的查询")
    def join_requirements(values, option):
        """解析 QUERY:FRAGMENT 参数，校验查询和 Fragment 编号后返回结构化要求。"""
        result = []
        for value in values:
            name, separator, fragment = value.partition(":")
            if not separator or name not in {case[0] for case in queries} or not fragment.isdecimal():
                parser.error(f"{option} 需要本轮的 QUERY:FRAGMENT")
            result.append((name, fragment))
        return result

    required_join_pipeline = join_requirements(args.require_join_pipeline, "--require-join-pipeline")
    required_join_aggregation = join_requirements(args.require_join_aggregation, "--require-join-aggregation")
    required_join_input_aggregation = join_requirements(args.require_join_input_aggregation,
                                                       "--require-join-input-aggregation")
    if not set(args.compare_query or ()) <= {name for name, _, _ in queries}:
        parser.error("--compare-query 必须包含在本轮查询集合中")
    root.mkdir(parents=True, mode=0o700)
    warehouse = root / "warehouse"
    warehouse.mkdir()
    tpch = {"tpch": "connector.name=tpch\ntpch.double-type-mapping=DECIMAL\ntpch.splits-per-node=2\n"}
    os.environ["XDUCKDB_TRINO_SHARED_SECRET"] = secrets.token_urlsafe(32)
    for env_key in ("XDUCKDB_S3_PREFIX", "XDUCKDB_S3_ENDPOINT", "XDUCKDB_S3_USE_SSL",
                    "XDUCKDB_HTTPFS_EXTENSION", "XDUCKDB_FIXTURE_CA"):
        os.environ.pop(env_key, None)
    java_port, java_a, java_b = choose_ports(["127.0.0.1"] * 3)
    java_endpoint = f"http://127.0.0.1:{java_port}"
    # 冻结脚本也可能从仓内 test/localrun 启动，Git 路径限定从仓库根解释。
    repo = subprocess.check_output(
        ["git", "-C", str(Path(__file__).resolve().parent), "rev-parse", "--show-toplevel"], text=True).strip()
    started = time.monotonic()
    identity = {
        "trino_commit": TRINO_484, "worker_sha256": sha256(worker),
        "worker_source_commit": subprocess.check_output(["git", "-C", repo, "rev-parse", "HEAD"], text=True).strip(),
        "worker_source_dirty": bool(subprocess.check_output(
            ["git", "-C", repo, "status", "--porcelain", "--untracked-files=all", "--",
             "src", "CMakeLists.txt", "cmake", "third_party", "tests", "deploy/java-reference"])),
        "checkout_status": subprocess.check_output(
            ["git", "-C", repo, "status", "--porcelain", "--untracked-files=all"], text=True).splitlines(),
        "runner_sha256": sha256(Path(__file__)),
        "runtime_artifact_reader_sha256": sha256(Path(__file__).with_name("runtime_artifacts.py")),
        "source_schema": args.source_schema, "scale": scale, "decimal_mapping": "DECIMAL(12,2)",
        "scan_aggregation": os.environ.get("XDUCKDB_SCAN_AGGREGATION", "false"),
        "required_scan_aggregation": args.require_scan_aggregation,
        "final_aggregation": os.environ.get("XDUCKDB_FINAL_AGGREGATION", "false"),
        "required_final_aggregation": args.require_final_aggregation,
        "join_pipeline": os.environ.get("XDUCKDB_JOIN_PIPELINE", "false"),
        "exchange_prefetch": os.environ.get("XDUCKDB_EXCHANGE_PREFETCH", "false"),
        "required_join_pipeline": args.require_join_pipeline,
        "required_join_aggregation": args.require_join_aggregation,
        "required_join_input_aggregation": args.require_join_input_aggregation,
        "capture_task_timing": args.capture_task_timing,
        "capture_exchange_timing": args.capture_exchange_timing,
        "exchange_request_bytes": int(os.environ.get("XDUCKDB_EXCHANGE_REQUEST_BYTES") or "65536"),
        "duckdb_resources": {
            key: os.environ.get(name) or default for key, name, default in (
                ("threads", "XDUCKDB_DUCKDB_THREADS", "2"),
                ("compute_threads", "XDUCKDB_COMPUTE_THREADS", "2"),
                ("memory_bytes", "XDUCKDB_DUCKDB_MEMORY_BYTES", "268435456"),
                ("spill_bytes", "XDUCKDB_DUCKDB_SPILL_BYTES", "2147483648"),
                ("active_tasks", "XDUCKDB_MAX_ACTIVE_TASKS", "16"),
                ("hash_output_buffer_bytes", "XDUCKDB_HASH_OUTPUT_BUFFER_BYTES", "1048576"),
            )
        },
        "query_max_run_time_seconds": QUERY_RUN_LIMIT_SECONDS,
        "fixture_timeout_seconds": args.fixture_timeout_seconds,
        "probe_timeout_seconds": args.probe_timeout_seconds,
        "java_worker_heap_mib": args.java_worker_heap_mib,
        "java_spill": args.java_spill,
        "java_version": subprocess.check_output(["java", "-version"], stderr=subprocess.STDOUT, text=True).splitlines()[0],
        "topology": "单宿主机，两个 Coordinator，各有两个专用 Worker",
        "storage": "REST Catalog 与 S3 Parquet" if args.seaweedfs else "JDBC/SQLite Catalog 与本地 Parquet",
    }
    paired_passed = not baseline_worker
    concurrent_passed = not args.concurrency
    memory_passed = not args.check_query_memory
    affinities = args.cpus or (None,) * 4
    coordinator_cpu, client_cpu, worker_a_cpu, worker_b_cpu = affinities

    masks = {cpu: {cpu} for cpu in affinities}
    if args.worker_extra_cpus:
        for cpu, extra in zip((worker_a_cpu, worker_b_cpu), args.worker_extra_cpus):
            masks[cpu].add(extra)
        identity["worker_extra_cpus"] = args.worker_extra_cpus

    def verify_affinity(topology, pids):
        """在测试开始前核对两个 Worker 进程的实际绑核并保存证据。"""
        if not args.cpus:
            return
        actual = [os.sched_getaffinity(pid) for pid in pids]
        if actual != [masks[worker_a_cpu], masks[worker_b_cpu]]:
            raise RuntimeError(f"{topology}: Worker CPU affinity differs from requested masks")
        identity.setdefault("worker_affinity", {})[topology] = [sorted(mask) for mask in actual]

    def on_cpu(cpu):
        """返回绑定指定 CPU 的上下文管理器；CPU 为 None 时不改变进程亲和性。"""
        return launch_on(masks[cpu]) if cpu is not None else nullcontext()

    with ExitStack() as stack:
        stack.enter_context(on_cpu(client_cpu))
        if args.seaweedfs:
            catalog = start_object_store(stack, root, args.seaweedfs.resolve(), "127.0.0.1", os.environ,
                                         args.httpfs.resolve())
            identity["seaweedfs_sha256"] = sha256(args.seaweedfs)
            identity["httpfs_sha256"] = sha256(args.httpfs)
        else:
            initialize_catalog(root / "catalog.sqlite")
            catalog = (
                "connector.name=iceberg\niceberg.catalog.type=jdbc\niceberg.jdbc-catalog.catalog-name=fixture\n"
                "iceberg.jdbc-catalog.driver-class=org.sqlite.JDBC\n"
                f"iceberg.jdbc-catalog.connection-url=jdbc:sqlite:{root / 'catalog.sqlite'}\n"
                "iceberg.jdbc-catalog.default-warehouse-dir=local:///lake\niceberg.jdbc-catalog.schema-version=V0\n"
                f"fs.local.enabled=true\nlocal.location={warehouse}\n"
            )
        java_pids = []
        for name, port, cpu in (("java-coordinator", java_port, coordinator_cpu), ("java-a", java_a, worker_a_cpu),
                                ("java-b", java_b, worker_b_cpu)):
            with on_cpu(cpu):
                start_trino(stack, launcher, root / name, port, name == "java-coordinator",
                            f"discovery.uri={java_endpoint}\n", catalog, os.environ, extra_catalogs=tpch,
                            heap_mib=1024 if name == "java-coordinator" else args.java_worker_heap_mib,
                            spill_directory=root / "java-spill" / name if args.java_spill else None)
            if name != "java-coordinator":
                java_pids.append(int((root / name / "data/var/run/launcher.pid").read_text()))

        def start_native(topology, binary, expected_sha256, expected_duckdb_sha256):
            """启动 Native Coordinator 和 DuckDB Worker，采集运行时身份并注册进程回收。"""
            # 旧版协调器要等首轮负载结束才启动，提前选号可能被同期出站连接占用。
            port, = choose_ports(["127.0.0.1"])
            directory = root / f"{topology}-coordinator"
            with on_cpu(coordinator_cpu):
                start_trino(stack, launcher, directory, port, True,
                            "discovery.type=ANNOUNCE\n", catalog, os.environ, read_only=True)
            endpoint = wait_for_coordinator(f"http://127.0.0.1:{port}", directory)
            worker_args = SimpleNamespace(worker=str(binary), catalog_id="lake:normal:default", warehouse=warehouse,
                                          coordinator_port=port, environment=ENVIRONMENT,
                                          spill_root=root / "spill" / topology,
                                          worker_environment=baseline_env if topology == "baseline" else {})
            pids = []
            ports = {}
            digests = {}
            library_digests = {}
            startup_identity = {"expected_worker_sha256": expected_sha256,
                                "expected_duckdb_library_sha256": expected_duckdb_sha256, "workers": {}}
            startup_path = root / f"{topology}-runtime.json"
            try:
                for node, cpu in zip(sorted(NATIVE_NODES), (worker_a_cpu, worker_b_cpu)):
                    with on_cpu(cpu):
                        process, worker_port = start_worker(stack, worker_args, node)
                    digest = sha256(Path(f"/proc/{process.pid}/exe"))
                    startup_identity["workers"][node] = {"worker_sha256": digest}
                    if digest != expected_sha256:
                        raise RuntimeError(f"{topology}/{node}: running Worker differs from the input artifact")
                    try:
                        library_digest = loaded_duckdb_sha256(process.pid)
                    except (RuntimeError, OSError) as error:
                        raise RuntimeError(f"{topology}/{node}: could not identify the loaded DuckDB library") from error
                    startup_identity["workers"][node]["duckdb_library_sha256"] = library_digest
                    if expected_duckdb_sha256 is None:
                        expected_duckdb_sha256 = library_digest
                    if library_digest != expected_duckdb_sha256:
                        raise RuntimeError(f"{topology}/{node}: loaded DuckDB library SHA256 differs from the expected digest")
                    digests[node] = digest
                    library_digests[node] = library_digest
                    pids.append(process.pid)
                    ports[node] = worker_port
            finally:
                write_json(startup_path, startup_identity)
            wait_for_worker_nodes(endpoint, NATIVE_NODES, settle=6)
            verify_affinity(topology, pids)
            identity.setdefault("running_worker_sha256", {})[topology] = digests
            identity.setdefault("running_duckdb_library_sha256", {})[topology] = library_digests
            return endpoint, pids, ports

        wait_for_coordinator(java_endpoint, root / "java-coordinator")
        wait_for_worker_nodes(
            java_endpoint,
            JAVA_NODES,
            timeout=args.java_node_ready_timeout_seconds,
            settle=2,
            diagnostic_directories=[root / "java-coordinator", root / "java-a", root / "java-b"],
        )
        verify_affinity("java", java_pids)
        fixture = make_fixture(java_endpoint, args.source_schema, write_timeout=args.fixture_timeout_seconds)
        write_json(root / "fixture.json", fixture)
        native_endpoint, native_pids, native_ports = start_native(
            "native", worker, identity["worker_sha256"], args.duckdb_library_sha256)

        outcomes = run_cases(java_endpoint, native_endpoint, queries, root,
                             capture_fragments=args.capture_fragments,
                             required_scan_aggregation=args.require_scan_aggregation,
                             required_final_aggregation=args.require_final_aggregation,
                             required_join_pipeline=required_join_pipeline, required_join_aggregation=required_join_aggregation,
                             required_join_input_aggregation=required_join_input_aggregation,
                             native_ports=native_ports, capture_task_timing=args.capture_task_timing,
                             capture_exchange_timing=args.capture_exchange_timing)
        if args.check_query_memory:
            memory_status = (check_query_memory(java_endpoint, native_endpoint, native_ports, queries, root)
                             if outcomes["PASS"] == len(queries) else "SKIPPED_BY_GATE")
            identity["query_memory"] = {"status": memory_status}
            memory_passed = memory_status == "PASS"
            if memory_status != "SKIPPED_BY_GATE":
                identity["query_memory"]["sha256"] = sha256(root / "query-memory.json")
        if baseline_worker and outcomes["PASS"] == len(queries):
            baseline_sha256 = sha256(baseline_worker)
            baseline_endpoint, baseline_pids, baseline_worker_ports = start_native(
                "baseline", baseline_worker, baseline_sha256, args.baseline_duckdb_library_sha256)
            topologies = {"java": (java_endpoint, java_pids), "baseline": (baseline_endpoint, baseline_pids),
                          "native": (native_endpoint, native_pids)}
            summaries = {}
            with (root / "paired.jsonl").open("x", buffering=1) as evidence:
                for name, _, sql in queries:
                    if args.compare_query and name not in args.compare_query:
                        continue
                    summary = paired_queries(topologies, name, sql, args.warmups, args.samples, evidence)
                    summaries[name] = summary
                    print(f"{name}: paired median {json.dumps(summary)}", flush=True)
            identity["paired"] = {
                "baseline_environment": baseline_env,
                "baseline_worker_sha256": baseline_sha256, "warmups": args.warmups, "samples": args.samples,
                "baseline_join_pipeline": "false" if args.baseline_disable_join_pipeline else identity["join_pipeline"],
                "cpus": args.cpus, "java_heap_bytes": args.java_worker_heap_mib * 1024 ** 2,
                "peak_worker_rss_kib": {engine: process_memory(pids) for engine, (_, pids) in topologies.items()},
                "sha256": sha256(root / "paired.jsonl"), "summary": summaries,
            }
            paired_passed = all(result["summary"] for result in summaries.values())
        # 先完成轮换预热和测量，避免旧版刚启动就直接计入并发首批。
        if args.concurrency and outcomes["PASS"] == len(queries) and paired_passed:
            targets = [("native", native_endpoint, native_pids, native_ports)]
            if args.java_concurrency:
                targets.append(("java", java_endpoint, java_pids, None))
            if args.baseline_threads:
                targets.append(("baseline", baseline_endpoint, baseline_pids, baseline_worker_ports))
            concurrent_passed = True
            for topology, endpoint, pids, ports in targets:
                load = concurrent_queries(endpoint, pids, queries, root, args.concurrency, args.concurrent_rounds,
                                          topology=topology, ports=ports)
                identity["concurrent" if topology == "native" else topology + "_concurrent"] = load
                if load["counts"] != {"PASS": sum(args.concurrency) * args.concurrent_rounds} or load["post_load"] != "PASS":
                    concurrent_passed = False
        elif args.concurrency:
            identity["concurrent"] = {"status": "SKIPPED_BY_GATE"}
        probe_results = run_probes(java_endpoint, native_endpoint, fixture, root, args.capture_fragments,
                                   args.probe_timeout_seconds)
        write_json(root / "probes.json", probe_results)
        verify_fixture(java_endpoint, fixture, evidence_path=root / "snapshot-readback.json")

    files = ["fixture.json", "snapshot-readback.json", "probes.json", "probe-progress.jsonl", "cases.jsonl",
             "native-runtime.json"]
    if "baseline" in identity["running_worker_sha256"]:
        files.append("baseline-runtime.json")
    write_json(root / "identity.json", {
        **identity, "counts": dict(outcomes), "cases": [name for name, _, _ in queries],
        "duration_seconds": round(time.monotonic() - started, 3),
        "sha256": {name: sha256(root / name) for name in files},
    })
    return int(outcomes["PASS"] != len(queries) or any(probe["status"] != "PASS" for probe in probe_results)
               or not paired_passed or not concurrent_passed or not memory_passed)


if __name__ == "__main__":
    raise SystemExit(main())
