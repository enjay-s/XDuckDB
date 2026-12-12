"""在同一 Iceberg 快照上对照扫描、聚合及双路 HASH 交换的分区 Join。"""

import argparse
from collections import Counter
import ipaddress
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import signal
import socket
import ssl
import time
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen

from verify import execute, fetch
from verify_native_scan import run_expected_failure, run_query, start_worker, worker_task_token


def verify_tls_listener(endpoint, address, ca):
    """验证 HTTPS Task 端点拒绝无认证、不可信 CA、错误 IP SAN 和明文请求，并返回可归档的安全检查结果。"""
    try:
        fetch(endpoint + "/v1/task/local/status")
    except HTTPError as error:
        if error.code != 401:
            raise
    else:
        raise RuntimeError("HTTPS Task endpoint accepted missing internal authentication")

    for context, host in ((ssl.create_default_context(), address[0]),
                          (ssl.create_default_context(cafile=ca), "192.0.2.254")):
        try:
            with socket.create_connection(address, timeout=5) as raw:
                with context.wrap_socket(raw, server_hostname=host):
                    pass
        except ssl.SSLCertVerificationError:
            continue
        raise RuntimeError("HTTPS Task endpoint passed validation with an untrusted CA or mismatched IP SAN")

    with socket.create_connection(address, timeout=5) as raw:
        raw.sendall(b"GET /v1/task/local/status HTTP/1.1\r\nHost: fixture\r\nConnection: close\r\n\r\n")
        try:
            data = raw.recv(512)
        except ConnectionResetError:
            data = b""
        if data.startswith(b"HTTP/"):
            raise RuntimeError("HTTPS Task listener responded to a plaintext HTTP request")
    return {"missing_internal_authentication": 401, "untrusted_ca": "rejected",
            "mismatched_ip_san": "rejected", "plaintext": "rejected"}


def query_tasks(query):
    """展平 QueryInfo 中所有非 coordinator-only Stage 的 TaskStatus，保留原始顺序供路由和状态断言。"""
    return [task["taskStatus"] for stage in (query.get("stages") or {}).get("stages", [])
            for task in stage["tasks"]]


def limit_stages(query):
    """提取非 coordinator Stage 的 LIMIT 节点和 Task 输出，保留 partial、count 与端点，用于核对下推和终态路由。"""
    stages = []
    for stage in (query.get("stages") or {}).get("stages", []):
        if stage["coordinatorOnly"]:
            continue
        pending = [stage["plan"]["root"]]
        nodes = []
        while pending:
            node = pending.pop()
            entry = {"type": node["@type"]}
            if node["@type"] == "limit":
                entry.update(count=node["count"], partial=node["partial"])
            nodes.append(entry)
            pending.extend(reversed(node.get("sources", [])))
            if "source" in node:
                pending.append(node["source"])
        stages.append({"state": stage["state"], "plan": nodes, "tasks": [
            {"id": task["taskStatus"]["taskId"], "node": task["taskStatus"]["nodeId"],
             "state": task["taskStatus"]["state"], "output_rows": task["stats"]["outputPositions"],
             "endpoint": task["taskStatus"]["self"]}
            for task in stage["tasks"]]})
    return stages


def verify_limits(java, native, snapshot, worker_endpoints):
    """在同一 Iceberg 快照运行有界、过滤和短输入 LIMIT，比较 Java 行集并核对 partial/final Stage、行数和端点。"""
    cases = [
        ("bounded", "", 2, [[1, 10], [2, None], [3, 7], [4, 5], [5, 5]]),
        ("filtered", " WHERE amount >= 5", 3, [[1, 10], [3, 7], [4, 5], [5, 5]]),
        ("short_input", "", 9, [[1, 10], [2, None], [3, 7], [4, 5], [5, 5]]),
    ]
    results = []
    for name, where, count, eligible in cases:
        sql = f"SELECT id, amount FROM {snapshot}{where} LIMIT {count}"
        candidates = Counter(map(tuple, eligible))
        java_id, java_rows = execute(java, sql)
        java_stages = limit_stages(fetch(f"{java}/v1/query/{java_id}"))
        if len(java_rows) != min(count, len(eligible)) or Counter(map(tuple, java_rows)) - candidates:
            raise RuntimeError(f"{name}: unexpected Java LIMIT result {java_id}: {java_rows}")
        try:
            native_id, native_rows = execute(native, sql)
        except RuntimeError as error:
            raise RuntimeError(f"{name}: Java {java_id} planned {java_stages}. XDuckDB failed: {error}") from error
        if len(native_rows) != len(java_rows) or Counter(map(tuple, native_rows)) - candidates:
            raise RuntimeError(f"{name}: unexpected XDuckDB LIMIT result {native_id}: {native_rows}")
        query = fetch(f"{native}/v1/query/{native_id}")
        stages = limit_stages(query)
        if (query["state"] != "FINISHED" or not query["finalQueryInfo"] or len(stages) != 2 or
                any(stage["state"] != "FINISHED" or not stage["tasks"] for stage in stages)):
            raise RuntimeError(f"{name}: missing final LIMIT stages for {native_id}")
        tasks = [task for stage in stages for task in stage["tasks"]]
        if any(task["node"] not in worker_endpoints or task["state"] not in ("FINISHED", "CANCELED", "ABORTED") or
               task["endpoint"] != f"{worker_endpoints[task['node']]}/v1/task/{task['id']}"
               for task in tasks):
            raise RuntimeError(f"{name}: incorrect LIMIT route or terminal state {tasks}")
        final = [stage for stage in stages if any(node["type"] == "limit" and not node["partial"]
                                                  for node in stage["plan"])]
        if (len(final) != 1 or [(task["state"], task["output_rows"]) for task in final[0]["tasks"]] !=
                [("FINISHED", len(native_rows))]):
            raise RuntimeError(f"{name}: LIMIT final stage did not emit the expected number of rows")
        leaf = next(stage for stage in stages if stage is not final[0])
        if (not any(node == {"type": "limit", "count": count, "partial": True} for node in leaf["plan"]) or
                any(task["output_rows"] > count for task in leaf["tasks"]) or
                (name == "short_input" and any(task["state"] != "FINISHED" for task in leaf["tasks"]))):
            raise RuntimeError(f"{name}: LIMIT leaf Tasks did not observe their row bound and EOF contract")
        results.append({"name": name, "sql": sql, "query_id": native_id, "java_query_id": java_id,
                        "java_rows": java_rows, "eligible_rows": eligible, "rows": native_rows,
                        "java_stages": java_stages, "stages": stages})
    return results


def verify_union_aggregations(java, native, snapshot, worker_endpoints):
    """验证 UNION ALL、分组 UNION 和全局聚合组合的结果多重集及对应聚合执行路径。"""
    union = (f"SELECT id, amount FROM {snapshot} WHERE id <= 3 "
             f"UNION ALL SELECT id, amount FROM {snapshot} WHERE id >= 3")
    cases = (
        ("union_all", union, [[1, 10], [2, None], [3, 7], [3, 7], [4, 5], [5, 5]], None),
        ("grouped_union_all", f"SELECT id, count(*) FROM ({union}) GROUP BY id",
         [[1, 1], [2, 1], [3, 2], [4, 1], [5, 1]], "aggregation"),
        ("grouped_union_null", f"SELECT amount, count(*) FROM ({union}) GROUP BY amount",
         [[None, 1], [5, 2], [7, 2], [10, 1]], "aggregation"),
        ("union_of_global_aggregates",
         f"SELECT sum(total) FROM (SELECT sum(id) AS total FROM {snapshot} "
         f"UNION ALL SELECT sum(amount) AS total FROM {snapshot})", [[42]], "aggregation"),
    )
    return verify_set_operation_cases(java, native, worker_endpoints, cases)


def verify_set_operations(java, native, snapshot, worker_endpoints):
    """覆盖 UNION、INTERSECT、EXCEPT 的 DISTINCT 和 ALL 语义，以及它们对应的聚合或 Window 计划分类。"""
    lhs = f"SELECT amount FROM {snapshot} WHERE id >= 2"
    rhs = f"SELECT amount FROM {snapshot} WHERE id <> 3"
    cases = (
        ("union_distinct", f"{lhs} UNION DISTINCT {rhs}", [[None], [5], [7], [10]], "aggregation"),
        ("intersect_distinct", f"{lhs} INTERSECT DISTINCT {rhs}", [[None], [5]], "aggregation"),
        ("intersect_all", f"{lhs} INTERSECT ALL {rhs}", [[None], [5], [5]], "window"),
        ("except_distinct", f"{lhs} EXCEPT DISTINCT {rhs}", [[7]], "aggregation"),
        ("except_all", f"{lhs} EXCEPT ALL {rhs}", [[7]], "window"),
        ("except_all_left_duplicates", f"{lhs} EXCEPT ALL SELECT amount FROM {snapshot} WHERE id <= 1",
         [[None], [7], [5], [5]], "window"),
    )
    return verify_set_operation_cases(java, native, worker_endpoints, cases)


def verify_iceberg_boolean(java, native, catalog_schema, table_name, worker_endpoints):
    """创建 BOOLEAN Iceberg 表并验证投影、三值逻辑、分组类型、JSON 布尔区分和 BOOLEAN HASH Exchange 路由。"""
    name = f"{table_name}_boolean"
    table = f"{catalog_schema}.{name}"
    execute(java, f"CREATE TABLE {table} (id BIGINT, active BOOLEAN) WITH (format_version=2, format='PARQUET')")
    for rows in ("(1, TRUE), (2, FALSE), (3, NULL)", "(4, FALSE), (5, NULL), (6, TRUE)"):
        execute(java, f"INSERT INTO {table} VALUES {rows}")
    snapshots = f'SELECT snapshot_id FROM {catalog_schema}."{name}$snapshots" ORDER BY committed_at DESC LIMIT 1'
    _, snapshot = execute(java, snapshots)
    _, files = execute(java, f'SELECT count(*) FROM {catalog_schema}."{name}$files" WHERE content = 0')
    if files != [[2]] or len(snapshot) != 1:
        raise RuntimeError(f"{name}: expected two Parquet files and one current snapshot")
    source = f"{table} FOR VERSION AS OF {snapshot[0][0]}"
    cases = (
        ("boolean_projection", f"SELECT id, active FROM {source}", ("bigint", "boolean"),
         [[1, True], [2, False], [3, None], [4, False], [5, None], [6, True]]),
        ("boolean_true", f"SELECT id, active FROM {source} WHERE active", ("bigint", "boolean"),
         [[1, True], [6, True]]),
        ("boolean_false", f"SELECT id, active FROM {source} WHERE NOT active", ("bigint", "boolean"),
         [[2, False], [4, False]]),
        ("boolean_null", f"SELECT id, active FROM {source} WHERE active IS NULL", ("bigint", "boolean"),
         [[3, None], [5, None]]),
        ("boolean_group", f"SELECT active, count(active), count(*) FROM {source} GROUP BY active",
         ("boolean", "bigint", "bigint"), [[True, 2, 2], [False, 2, 2], [None, 0, 2]]),
    )
    results = []
    for case, sql, types, expected in cases:
        java_id, java_rows = execute(java, sql)
        try:
            result = run_query(native, sql)
        except RuntimeError as error:
            raise RuntimeError(f"{case}: Java {java_id} returned {java_rows}. XDuckDB failed: {error}") from error
        native_id = result["query_id"]
        # JSON 区分布尔值和整数。Python 的 True == 1 会掩盖跨协议类型偏差。
        oracle = Counter(map(json.dumps, expected))
        if Counter(map(json.dumps, java_rows)) != oracle or Counter(map(json.dumps, result["rows"])) != oracle:
            raise RuntimeError(f"{case}: typed rows differ from the fixture for Java {java_id}, XDuckDB {native_id}")
        java_query = fetch(f"{java}/v1/query/{java_id}")
        query = fetch(f"{native}/v1/query/{native_id}")
        for compared in (java_query, query):
            stage_tree = compared["stages"]
            output = next(stage["plan"]["root"] for stage in stage_tree["stages"]
                          if stage["stageId"] == stage_tree["outputStageId"])
            if tuple(column["type"] for column in output["outputs"]) != types:
                raise RuntimeError(f"{case}: unexpected output types for {compared['queryId']}")
        stages = [stage for stage in query["stages"]["stages"] if not stage["coordinatorOnly"]]
        partitions = [stage["plan"]["outputPartitioningScheme"]["partitioning"] for stage in stages]
        boolean_hash = any(partition["handle"]["connectorHandle"]["function"] == "HASH" and
                           [arg["expression"]["type"] for arg in partition["arguments"]] == ["boolean"]
                           for partition in partitions)
        placed = {task[2] for task in result["tasks"]}
        if (not query["finalQueryInfo"] or placed != set(worker_endpoints) or
                any(stage["state"] != "FINISHED" or not stage["tasks"] for stage in stages) or
                any(state != "FINISHED" or result["task_endpoints"][task] != f"{worker_endpoints[node]}/v1/task/{task}"
                    for _, task, node, state in result["tasks"])):
            raise RuntimeError(f"{case}: incomplete data Stage route for {native_id}")
        if case == "boolean_group" and (not boolean_hash or not result["exchange_consumers"]):
            raise RuntimeError(f"{case}: expected Boolean HASH and remote pages for {native_id}")
        results.append({"name": case, "sql": sql, "java_query_id": java_id, "types": types,
                        "expected": expected, "data_stages": len(stages), "hash_output": boolean_hash, **result})
    _, after = execute(java, snapshots)
    if after != snapshot:
        raise RuntimeError(f"{name}: changed Iceberg snapshot")
    return {"snapshot_id": snapshot[0][0], "data_files": files[0][0], "queries": results}


def verify_set_operation_cases(java, native, worker_endpoints, cases):
    """逐案比较 Java 与 Native 结果、列类型、三个数据 Stage、Task 端点和多输入计划形态。"""
    results = []
    for name, sql, expected, operator in cases:
        java_id, java_rows = execute(java, sql)
        baseline = fetch(f"{java}/v1/query/{java_id}")
        try:
            result = run_query(native, sql)
        except RuntimeError as error:
            raise RuntimeError(f"{name}: Java {java_id} returned {java_rows}. XDuckDB failed: {error}") from error
        native_id = result["query_id"]
        query = fetch(f"{native}/v1/query/{native_id}")
        stages = [stage for stage in query["stages"]["stages"] if not stage["coordinatorOnly"]]
        if (Counter(map(tuple, java_rows)) != Counter(map(tuple, expected)) or
                Counter(map(tuple, result["rows"])) != Counter(map(tuple, expected))):
            raise RuntimeError(f"{name}: Java {java_id} returned {java_rows}, XDuckDB {native_id} "
                               f"returned {result['rows']}, expected {expected}")
        if not query["finalQueryInfo"] or len(stages) != 3:
            raise RuntimeError(f"{name}: missing final data stages for {native_id}")
        for stage in stages:
            if stage["state"] != "FINISHED" or not stage["tasks"]:
                raise RuntimeError(f"{name}: incomplete Stage {stage['stageId']} for {native_id}")
            for item in stage["tasks"]:
                task = item["taskStatus"]
                node = task["nodeId"]
                if (node not in worker_endpoints or task["state"] != "FINISHED" or
                        task["self"] != f"{worker_endpoints[node]}/v1/task/{task['taskId']}"):
                    raise RuntimeError(f"{name}: unexpected data Task {task['taskId']} at {node}")
        output = next(stage["plan"]["root"] for stage in stages if stage["stageId"] == result["output_stage"])
        java_output = next(stage["plan"]["root"] for stage in baseline["stages"]["stages"]
                           if stage["stageId"] == baseline["stages"]["outputStageId"])
        if [column["type"] for column in output["outputs"]] != [column["type"] for column in java_output["outputs"]]:
            raise RuntimeError(f"{name}: output types differ from Java {java_id}")
        pending = [output]
        local_multi_input = False
        node_types = set()
        while pending:
            node = pending.pop()
            node_types.add(node["@type"])
            sources = node.get("sources", [])
            if node["@type"] == "exchange" and node["scope"] == "LOCAL" and len(sources) > 1:
                local_multi_input = True
            pending.extend(sources)
            if "source" in node:
                pending.append(node["source"])
        if local_multi_input != (operator is not None) or (operator is not None and operator not in node_types):
            raise RuntimeError(f"{name}: target multi-input plan changed for {native_id}")
        results.append({"name": name, "sql": sql, "java_query_id": java_id,
                        "expected": expected, "output_plan": output, **result})
    return results


def summarize_worker_node_diagnostics(directories, max_bytes=12000):
    """收集成员等待超时所需的有界 Trino 启动日志尾部。"""
    snippets = []
    for directory in directories or ():
        root = Path(directory)
        candidates = [root / "data" / "var" / "log" / "server.log",
                      root / "data" / "var" / "log" / "launcher.log"]
        candidates.extend(sorted((root / "data" / "var" / "log").glob("server.log*"))[:3])
        seen = set()
        for path in candidates:
            if path in seen or not path.is_file():
                continue
            seen.add(path)
            try:
                data = path.read_bytes()[-max_bytes:]
                text = data.decode("utf-8", errors="replace")
            except OSError as error:
                text = f"无法读取日志：{type(error).__name__}: {error}"
            snippets.append(f"--- {path} (tail {max_bytes} bytes) ---\n{text}")
    if not snippets:
        return "未找到可读取的 Trino server/launcher 日志"
    return "\n".join(snippets)


def wait_for_worker_nodes(endpoint, expected, timeout=120, settle=0, diagnostic_directories=()):
    """等待系统节点集合精确收敛，并在超时时保留最后观测和日志证据。"""
    deadline = time.monotonic() + timeout
    stable_since = None
    last_nodes = set()
    last_error = None
    while time.monotonic() < deadline:
        try:
            _, rows = execute(endpoint, "SELECT node_id FROM system.runtime.nodes WHERE NOT coordinator AND state = 'active'")
        except (HTTPError, OSError, RuntimeError) as error:
            last_error = f"{type(error).__name__}: {error}"
            rows = []
        now = time.monotonic()
        last_nodes = {row[0] for row in rows}
        if last_nodes != expected:
            stable_since = None
        else:
            if stable_since is None:
                stable_since = now
            if now - stable_since >= settle:
                return
        time.sleep(0.5)
    diagnostics = summarize_worker_node_diagnostics(diagnostic_directories)
    message = (
        f"Active Worker membership did not settle on {sorted(expected)} "
        f"after {timeout}s; last_observed={sorted(last_nodes)}"
    )
    if last_error:
        message += f"; last_query_error={last_error}"
    if diagnostic_directories:
        message += "\n" + diagnostics
    raise TimeoutError(message)


def fail_query_on_worker_loss(endpoint, worker, victim, survivor, join_sql, session, coordinator_log, expected_exits):
    # 暂停本次 runner 启动的进程，使样本查询等到故障注入。
    """暂停并 SIGKILL 指定 Worker，关联 Coordinator 拒绝连接日志和 QueryInfo，验证传输错误分类及 Task URI 证据。"""
    worker.send_signal(signal.SIGSTOP)
    try:
        page = fetch(endpoint + "/v1/statement", join_sql, session)
        query_id = page["id"]
        query_url = endpoint + "/v1/query/" + query_id
        deadline = time.monotonic() + 8
        while page.get("nextUri") and time.monotonic() < deadline:
            try:
                query = fetch(query_url)
            except HTTPError as error:
                # 排队请求尚未创建完整 QueryInfo，先继续 statement 轮询。
                if error.code != 410:
                    raise
            else:
                observed = [task for task in query_tasks(query) if task["nodeId"] in (victim, survivor)]
                if query["state"] == "RUNNING" and {task["nodeId"] for task in observed} == {victim, survivor}:
                    break
            page = fetch(page["nextUri"])
        else:
            raise RuntimeError(f"{query_id}: query did not schedule tasks on both Workers before failure injection")
        start = time.monotonic()
        worker.kill()
        if worker.wait(timeout=5) != -signal.SIGKILL:
            raise RuntimeError(f"{victim} did not exit from fixture SIGKILL")
        expected_exits[worker.pid] = worker.returncode
    finally:
        # 在注入前出错时解除暂停，交回 ExitStack 的标准清理。
        if worker.poll() is None:
            worker.send_signal(signal.SIGCONT)

    deadline = start + 40
    while page.get("nextUri") and "error" not in page and time.monotonic() < deadline:
        page = fetch(page["nextUri"])
    error = page.get("error", {}).get("errorName")
    terminal = fetch(query_url)
    failure = terminal.get("failureInfo") or {}
    remote_host = failure.get("remoteHost")
    victim_tasks = {task["self"] for task in observed if task["nodeId"] == victim}
    victim_authorities = {urlsplit(uri).netloc for uri in victim_tasks}
    # RequestErrorTracker 在 Coordinator 日志记录具体 Task URI，API 的包装错误可能省略远端地址。
    refused_tasks = set()
    with coordinator_log.open() as log:
        for line in log:
            if "io.trino.server.remotetask.RequestErrorTracker" in line and "Server refused connection" in line:
                refused_tasks.update(uri for uri in victim_tasks if uri in line)
    endpoint_matches = bool(refused_tasks) and (remote_host is None or remote_host in victim_authorities)
    transport_errors = {"TOO_MANY_REQUESTS_FAILED", "REMOTE_TASK_ERROR", "REMOTE_HOST_GONE", "PAGE_TRANSPORT_TIMEOUT"}
    if terminal["state"] != "FAILED" or error not in transport_errors or not endpoint_matches:
        raise RuntimeError(f"{query_id}: expected Worker loss at {victim_authorities}, "
                           f"got {terminal['state']} / {error} at {remote_host}, refused {sorted(refused_tasks)}")
    return {
        "query_id": query_id, "state": terminal["state"], "error": error, "removed_node": victim,
        "failed_remote_host": remote_host or urlsplit(min(refused_tasks)).netloc,
        "refused_task_uris": sorted(refused_tasks),
        "failure_seconds": round(time.monotonic() - start, 3),
        "scheduled_tasks": sorted([task["taskId"], task["nodeId"], task["state"]] for task in observed),
        "final_tasks": sorted([task["taskId"], task["nodeId"], task["state"]] for task in query_tasks(terminal)),
    }


def main():
    """解析快照、端点和输出参数，运行投影、聚合与 Join 探针并写出逐用例对账证据。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", required=True)
    parser.add_argument("--warehouse", type=Path, required=True)
    parser.add_argument("--coordinator-port", type=int, required=True)
    parser.add_argument("--coordinator-host", default="127.0.0.1")
    parser.add_argument("--native-endpoints", nargs=2, metavar=("WORKER_A", "WORKER_B"), help="两组固定 IPv4:port")
    parser.add_argument("--worker-netns-pids", nargs=2, type=int, metavar=("PID_A", "PID_B"))
    parser.add_argument("--tls-fixture", type=Path, help="本次运行的 CA 和 Worker PEM 文件目录")
    parser.add_argument("--environment", required=True)
    parser.add_argument("--catalog-id", default="lake:normal:default")
    parser.add_argument("--java-endpoint", required=True)
    parser.add_argument("--table", required=True, help="包含 BIGINT id、amount 的 Iceberg 测试表")
    parser.add_argument("--varchar-column", help="在同一快照上加验给定 VARCHAR 列和 BIGINT id")
    parser.add_argument("--position-delete", action="store_true", help="修改专用样本表，由 Java 删除 id=4 并对照前后快照")
    parser.add_argument("--schema-evolution", action="store_true", help="修改专用样本表，验证改名、新增可空字段与时间旅行")
    parser.add_argument("--identity-partitions", action="store_true", help="在样本 schema 新建 identity 分区表并对账")
    parser.add_argument("--ascii-partition-paths", action="store_true", help="使用非空 ASCII 分区目录名，适配对象存储测试")
    parser.add_argument("--verify-read-only", action="store_true", help="验证只读 Coordinator 拒绝写入和 DDL")
    parser.add_argument("--ranking-window", action="store_true", help="在标准五行样本验证窗口函数与数据 Stage 路由")
    parser.add_argument("--plain-limit", action="store_true", help="核对五行 Iceberg 样本的无序 LIMIT 和终态路由")
    parser.add_argument("--union-aggregation", action="store_true", help="核对 UNION ALL、多路聚合状态和实际数据 Stage")
    parser.add_argument("--iceberg-boolean", action="store_true", help="验证 Iceberg BOOLEAN 列和跨 Stage 聚合")
    parser.add_argument("--worker-loss-log", type=Path, help="验证掉线时用于关联 Task URI 的本次 Coordinator 日志")
    parser.add_argument("--s3-prefix", help="验证样本数据文件位于此 S3 前缀")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*){2}", args.table):
        parser.error("Expected an unquoted catalog.schema.table")
    if args.varchar_column and not re.fullmatch(r"[a-z][a-z0-9_]*", args.varchar_column):
        parser.error("Expected an unquoted VARCHAR column")
    if args.output.exists() or not os.environ.get("XDUCKDB_TRINO_SHARED_SECRET"):
        parser.error("An unused output path and a local Trino shared secret are required")
    try:
        args.coordinator_host = str(ipaddress.IPv4Address(args.coordinator_host))
        worker_addresses = [("127.0.0.1", 0)] * 2
        if args.native_endpoints:
            worker_addresses = []
            for endpoint in args.native_endpoints:
                host, port = endpoint.split(":")
                worker_addresses.append((str(ipaddress.IPv4Address(host)), int(port)))
            if len(set(worker_addresses)) != 2 or any(not 1 <= port <= 65535 for _, port in worker_addresses):
                raise ValueError("Expected two distinct fixed Worker endpoints")
    except ValueError as error:
        parser.error(str(error))
    if args.coordinator_host != "127.0.0.1" and not args.native_endpoints:
        parser.error("A non-loopback Coordinator requires explicit Worker endpoints")
    if args.worker_netns_pids and (not args.native_endpoints or any(pid <= 1 for pid in args.worker_netns_pids)):
        parser.error("Worker network namespaces require valid process IDs and fixed Worker endpoints")
    if args.worker_loss_log and (not args.worker_netns_pids or not args.verify_read_only or not args.worker_loss_log.is_file()):
        parser.error("Worker loss testing requires the isolated read-only fixture and its Coordinator log")
    namespaces = {}
    if args.worker_netns_pids:
        namespaces = {node: os.readlink(f"/proc/{pid}/ns/net") for node, pid in zip(
            ("coordinator", "native-a", "native-b"), (os.getpid(), *args.worker_netns_pids))}
        if len(set(namespaces.values())) != 3:
            parser.error("Coordinator and Workers must use three different network namespaces")

    java = args.java_endpoint.rstrip("/")
    scheme = "https" if args.tls_fixture else "http"
    native = f"{scheme}://{args.coordinator_host}:{args.coordinator_port}"
    table = args.table
    catalog_schema, table_name = table.rsplit(".", 1)
    snapshot_query = f'SELECT snapshot_id FROM {catalog_schema}."{table_name}$snapshots" ORDER BY committed_at DESC LIMIT 1'
    _, before = execute(java, snapshot_query)
    if len(before) != 1 or not isinstance(before[0][0], int):
        raise RuntimeError("Fixture has no Iceberg snapshot")
    snapshot_id = before[0][0]
    snapshot = f"{table} FOR VERSION AS OF {snapshot_id}"
    s3_data_files = []
    if args.s3_prefix:
        _, rows = execute(java, f'SELECT file_path FROM {catalog_schema}."{table_name}$files" WHERE content = 0')
        s3_data_files = sorted(row[0] for row in rows)
        if len(s3_data_files) < 2 or any(not file.startswith(args.s3_prefix) for file in s3_data_files):
            raise RuntimeError("Expected multiple Iceberg data files inside the fixture S3 prefix")
    cases = [
        ("projection", f"SELECT amount, id FROM {snapshot}", 1, 0),
        ("filter", f"SELECT amount, id FROM {snapshot} WHERE amount > id", 1, 0),
        ("grouped_sum", f"SELECT amount, sum(id) FROM {snapshot} GROUP BY amount", 2, 2),
        ("global_sum", f"SELECT sum(id) FROM {snapshot}", 2, 1),
        ("partitioned_join", f"SELECT a.id, b.id FROM {snapshot} a JOIN {snapshot} b ON a.amount = b.amount", 3, 2),
    ]
    full_join = f"SELECT a.id, b.id FROM {snapshot} a FULL OUTER JOIN {snapshot} b ON a.amount = b.amount"
    full_join_rows = {
        "full_outer_join": [[1, 1], [2, None], [None, 2], [3, 3], [4, 4], [4, 5], [5, 4], [5, 5]],
        "full_outer_join_residual": [[1, None], [None, 1], [2, None], [None, 2], [3, None], [None, 3],
                                     [4, 5], [5, None], [None, 4]],
    }
    cases.extend((
        ("full_outer_join", full_join, 3, 2),
        ("full_outer_join_residual", full_join + " AND a.id < b.id", 3, 2),
    ))
    if args.varchar_column:
        cases.append(("varchar_projection", f"SELECT {args.varchar_column}, id FROM {snapshot}", 1, 0))
    sessions = dict.fromkeys(("partitioned_join", *full_join_rows), "join_distribution_type=PARTITIONED")
    baseline = {name: execute(java, sql, sessions.get(name)) for name, sql, _, _ in cases}
    for name, expected in full_join_rows.items():
        if Counter(map(tuple, baseline[name][1])) != Counter(map(tuple, expected)):
            raise RuntimeError(f"{name}: unexpected Java rows for {baseline[name][0]}")

    nodes = ("native-a", "native-b")
    with ExitStack() as stack:
        peers = ",".join(f"{host}:{port}" for host, port in worker_addresses) if args.native_endpoints else ""
        endpoints = {}
        processes = {}
        tls_checks = {}
        expected_exits = {}
        worker_logs = {}
        for node, (host, port), pid in zip(nodes, worker_addresses, args.worker_netns_pids or [None, None]):
            worker_log = args.output.parent / f"{node}.stdout.log"
            worker_logs[node] = worker_log
            process, bound_port = start_worker(stack, args, node, host, port, peers, pid,
                                               expected_exits=expected_exits, log_path=worker_log)
            processes[node] = process
            endpoints[node] = f"{scheme}://{host}:{bound_port}"
            if args.tls_fixture:
                tls_checks[node] = verify_tls_listener(endpoints[node], (host, bound_port), args.tls_fixture / "ca.pem")
        (args.output.parent / "worker-logs.json").write_text(
            json.dumps({node: str(path) for node, path in worker_logs.items()}, indent=2) + "\n")
        uris = set(endpoints.values())
        if args.verify_read_only:
            wait_for_worker_nodes(native, set(nodes), settle=6)
        else:
            deadline = time.monotonic() + 45
            announced_at = None
            while time.monotonic() < deadline:
                now = time.monotonic()
                if set(fetch(native + "/v1/announce")) == uris:
                    if announced_at is None:
                        announced_at = now
                    # Coordinator 的节点状态刷新间隔为 5 秒。
                    if now - announced_at >= 6:
                        break
                else:
                    announced_at = None
                time.sleep(1)
            else:
                raise TimeoutError("Native discovery did not settle on the two fixture processes")

        def run(case, single_partition=False):
            """执行单个投影用例，比较 Java 参考行、Task 位置、终态、Exchange 数量和自报端点。"""
            name, sql, stages, consumers = case
            java_query, expected = baseline[name]
            result = run_query(native, sql, sessions.get(name))
            tasks = result["tasks"]
            if sorted(result["rows"], key=repr) != sorted(expected, key=repr):
                raise RuntimeError(f"{name}: Native rows differ from Java {java_query}")
            actual_nodes = {task[2] for task in tasks}
            valid_nodes = len(tasks) == 1 and actual_nodes <= set(nodes) if single_partition else actual_nodes == set(nodes)
            if not valid_nodes or any(task[3] != "FINISHED" for task in tasks):
                raise RuntimeError(f"{name}: unexpected task placement or state {tasks}")
            if any(result["task_endpoints"].get(task[1]) != f"{endpoints[task[2]]}/v1/task/{task[1]}" for task in tasks):
                raise RuntimeError(f"{name}: TaskInfo self does not match the announced Worker endpoints")
            if len({task[0] for task in tasks}) != stages or len(result["exchange_consumers"]) != consumers:
                raise RuntimeError(f"{name}: unexpected stage or exchange consumer count")
            if consumers and {producer[1] for producer in result["exchange_producers"]} != set(nodes):
                raise RuntimeError(f"{name}: both leaf processes must produce rows")
            if name == "partitioned_join" or name in full_join_rows:
                output_stage = result["output_stage"]
                expected_producers = {
                    (task[1], task[2]) for task in tasks if task[0] != output_stage
                }
                actual_producers = {(task[0], task[1]) for task in result["exchange_producers"]}
                expected_consumers = {(task[1], task[2]) for task in tasks if task[0] == output_stage}
                actual_consumers = {(task[0], task[1]) for task in result["exchange_consumers"]}
                if len(tasks) != 6 or actual_producers != expected_producers or actual_consumers != expected_consumers:
                    raise RuntimeError(f"{name}: expected both workers on all stages with two producing branches: {result}")
            if name in full_join_rows:
                query = fetch(f"{native}/v1/query/{result['query_id']}")
                (stage,) = (stage for stage in query["stages"]["stages"] if stage["stageId"] == result["output_stage"])
                join = stage["plan"]["root"]
                if join["@type"] == "output":
                    join = join["source"]
                if (not query["finalQueryInfo"] or join.get("@type") != "join" or join.get("type") != "FULL" or
                        join.get("distributionType") != "PARTITIONED" or
                        (join.get("filter") is not None) != (name == "full_outer_join_residual")):
                    raise RuntimeError(f"{name}: missing expected FULL Join in {result['query_id']}")
                token = worker_task_token()
                context = ssl.create_default_context(cafile=args.tls_fixture / "ca.pem") if args.tls_fixture else None
                pipeline_joins = {}
                for stage_id, task_id, node, _ in tasks:
                    if stage_id != stage["stageId"]:
                        continue
                    if not re.fullmatch(r"[a-z0-9_.-]+", task_id):
                        raise RuntimeError(f"{name}: invalid Task ID")
                    request = Request(f"{endpoints[node]}/v1/task/{task_id}",
                                      headers={"X-Trino-Internal-Bearer": token})
                    with urlopen(request, timeout=5, context=context) as response:
                        pipeline_joins[task_id] = int(response.headers["X-XDuckDB-Pipeline-Joins"])
                expected_joins = int(os.environ.get("XDUCKDB_JOIN_PIPELINE") == "true")
                if len(pipeline_joins) != 2 or set(pipeline_joins.values()) != {expected_joins}:
                    raise RuntimeError(f"{name}: unexpected DuckDB Join pipeline counts {pipeline_joins}")
                result.update(join_type=join["type"], distribution=join["distributionType"],
                              match_filter=join.get("filter") is not None, pipeline_joins=pipeline_joins)
            return {"name": name, "sql": sql, "java_query_id": java_query, "expected": expected, **result}

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(run, cases))
        windows = []
        window_cases = (
            ("partitioned_row_number",
             f"SELECT id, row_number() OVER (PARTITION BY amount ORDER BY id) FROM {snapshot} ORDER BY id",
             [[1, 1], [2, 1], [3, 1], [4, 1], [5, 2]]),
            ("global_rank",
             f"SELECT id, rank() OVER (ORDER BY amount ASC NULLS FIRST), "
             f"dense_rank() OVER (ORDER BY amount ASC NULLS FIRST) FROM {snapshot} ORDER BY id",
             [[1, 5, 4], [2, 1, 1], [3, 4, 3], [4, 2, 2], [5, 2, 2]]),
        )
        for name, sql, expected in window_cases if args.ranking_window else ():
            java_query, java_rows = execute(java, sql)
            result = run_query(native, sql)
            if result["rows"] != java_rows or java_rows != expected:
                raise RuntimeError(f"{name}: Java {java_query} returned {java_rows}, Native {result['query_id']} "
                                   f"returned {result['rows']}, fixture expects {expected}")
            query = fetch(f"{native}/v1/query/{result['query_id']}")
            data_stages = [stage for stage in query["stages"]["stages"] if not stage["coordinatorOnly"]]
            window_stages = []
            for stage in data_stages:
                root = stage["plan"]["root"]
                while True:
                    if root["@type"] in ("output", "project"):
                        root = root["source"]
                    elif root["@type"] == "exchange" and root["scope"] == "LOCAL" and len(root["sources"]) == 1:
                        root = root["sources"][0]
                    else:
                        break
                if root["@type"] == "window":
                    window_stages.append(stage["stageId"])
                if stage["state"] != "FINISHED" or not stage["tasks"] or any(
                        task["taskStatus"]["nodeId"] not in nodes or task["taskStatus"]["state"] != "FINISHED"
                        for task in stage["tasks"]):
                    raise RuntimeError(f"{name}: unexpected route for data Stage {stage['stageId']}")
            if not query["finalQueryInfo"] or len(window_stages) != 1:
                raise RuntimeError(f"{name}: missing terminal Window Stage for {result['query_id']}")
            window_nodes = {task[2] for task in result["tasks"] if task[0] == window_stages[0]}
            if (name == "partitioned_row_number" and window_nodes != set(nodes)) or (
                    name == "global_rank" and len(window_nodes) != 1):
                raise RuntimeError(f"{name}: incorrect Window Stage placement {window_nodes}")
            windows.append({"name": name, "sql": sql, "java_query_id": java_query, "expected": expected,
                            "window_stage": window_stages[0], **result})
        if args.ranking_window:
            unsupported_window = (
                f"SELECT id, lag(amount) OVER (PARTITION BY amount ORDER BY id) FROM {snapshot} ORDER BY id")
            unsupported_java, unsupported_rows = execute(java, unsupported_window)
            if unsupported_rows != [[1, None], [2, None], [3, None], [4, None], [5, 5]]:
                raise RuntimeError(f"Unexpected Java LAG baseline: {unsupported_java}")
            window_rejection = {"sql": unsupported_window, "java_query_id": unsupported_java,
                                **run_expected_failure(native, unsupported_window, "REMOTE_TASK_ERROR")}
        limits = verify_limits(java, native, snapshot, endpoints) if args.plain_limit else []
        unions = verify_union_aggregations(java, native, snapshot, endpoints) if args.union_aggregation else []
        sets = verify_set_operations(java, native, snapshot, endpoints) if args.union_aggregation else []
        booleans = verify_iceberg_boolean(java, native, catalog_schema, table_name, endpoints) if args.iceberg_boolean else None
        worker_loss = None
        if args.worker_loss_log:
            join = next(case for case in cases if case[0] == "partitioned_join")
            victim, survivor = nodes
            worker_loss = fail_query_on_worker_loss(native, processes[victim], victim, survivor, join[1], sessions[join[0]],
                                                     args.worker_loss_log, expected_exits)
            wait_for_worker_nodes(native, {survivor})
            worker_loss["active_nodes_before_restart"] = [survivor]
            host, port = worker_addresses[0]
            _, replacement_port = start_worker(stack, args, victim, host, port, peers, args.worker_netns_pids[0])
            if replacement_port != port:
                raise RuntimeError("Replacement Worker did not reuse the fixture endpoint")
            wait_for_worker_nodes(native, set(nodes), settle=6)
            worker_loss["recovered_query"] = run(join)
        read_only = {}
        if args.verify_read_only:
            for name, sql in {
                "insert": f"INSERT INTO {table} (id) VALUES (BIGINT '99')",
                "delete": f"DELETE FROM {table} WHERE id = BIGINT '1'",
                "alter": f"ALTER TABLE {table} ADD COLUMN denied BIGINT",
                "create": f"CREATE TABLE {catalog_schema}.denied (id BIGINT)",
            }.items():
                read_only[name] = run_expected_failure(native, sql, "PERMISSION_DENIED")
        _, after = execute(java, snapshot_query)
        if after != before:
            raise RuntimeError("Iceberg snapshot changed during the differential run")
        deletion = None
        evolution = None
        partitioned = None
        if args.position_delete:
            files_sql = f'SELECT content, sum(record_count) FROM {catalog_schema}."{table_name}$files" GROUP BY content'
            _, files_before = execute(java, files_sql)
            data_files_sql = f'SELECT file_path FROM {catalog_schema}."{table_name}$files" WHERE content = 0'
            _, data_files_before = execute(java, data_files_sql)
            _, rows_before = execute(java, f"SELECT id FROM {snapshot}")
            if sorted(files_before) != [[0, 5]] or sorted(rows_before) != [[1], [2], [3], [4], [5]]:
                raise RuntimeError(f"Expected five original data rows with no deletes: {files_before}")
            delete_query, _ = execute(java, f"DELETE FROM {table} WHERE id = BIGINT '4'")
            _, files_after = execute(java, files_sql)
            _, data_files_after = execute(java, data_files_sql)
            if sorted(files_after) != [[0, 5], [1, 1]] or sorted(data_files_after) != sorted(data_files_before):
                raise RuntimeError(f"Expected one physical position delete without rewriting data: {files_after}")
            _, snapshots = execute(java, snapshot_query)
            deleted_snapshot = snapshots[0][0]
            if deleted_snapshot == snapshot_id:
                raise RuntimeError("DELETE did not produce a new snapshot")
            _, delete_files = execute(java, f'SELECT file_format, record_count FROM {catalog_schema}."{table_name}$files" WHERE content = 1')
            if delete_files != [["PARQUET", 1]]:
                raise RuntimeError(f"Expected one Parquet position-delete file: {delete_files}")
            deleted = f"{table} FOR VERSION AS OF {deleted_snapshot}"
            projections = [
                ("before", f"SELECT id FROM {snapshot}", [[1], [2], [3], [4], [5]], 1, 0),
                ("after", f"SELECT id FROM {deleted}", [[1], [2], [3], [5]], 1, 0),
                ("after_filter", f"SELECT amount, id FROM {deleted} WHERE amount >= id", [[5, 5], [7, 3], [10, 1]], 1, 0),
                ("after_sum", f"SELECT sum(id) FROM {deleted}", [[11]], 2, 1),
            ]
            if args.varchar_column == "label":
                projections.append(("after_varchar", f"SELECT id, label FROM {deleted}",
                                    [[1, "上海"], [2, ""], [3, None], [5, "plain"]], 1, 0))
            deletion = {"query_id": delete_query, "snapshot_id": deleted_snapshot,
                        "files_before": files_before, "files_after": files_after,
                        "data_files_unchanged": True, "queries": []}
            for name, sql, expected, stages, consumers in projections:
                baseline[name] = execute(java, sql)
                if sorted(baseline[name][1]) != expected:
                    raise RuntimeError(f"{name}: unexpected Java rows {baseline[name]}")
                deletion["queries"].append(run((name, sql, stages, consumers)))
        if args.schema_evolution:
            ids = [1, 2, 3, 5] if deletion else [1, 2, 3, 4, 5]
            _, existing = execute(java, f"SELECT id FROM {table}")
            if sorted(existing) != [[value] for value in ids]:
                raise RuntimeError("Schema evolution requires the generated fixture")
            files_sql = f'SELECT file_path FROM {catalog_schema}."{table_name}$files" WHERE content = 0'
            _, old_files = execute(java, files_sql)
            execute(java, f"ALTER TABLE {table} RENAME COLUMN region TO market")
            execute(java, f"ALTER TABLE {table} ADD COLUMN bonus BIGINT")
            execute(java, f"ALTER TABLE {table} ADD COLUMN note VARCHAR")
            execute(java, f"INSERT INTO {table} (id, market, amount, label, bonus, note) VALUES (6, 'north', 20, 'new', 40, '新列')")
            _, files = execute(java, files_sql)
            if len(files) != len(old_files) + 1 or any(path not in files for path in old_files):
                raise RuntimeError("Schema evolution must retain old data files and add one new file")
            _, snapshots = execute(java, snapshot_query)
            evolved_snapshot = snapshots[0][0]
            evolved = f"{table} FOR VERSION AS OF {evolved_snapshot}"
            old_rows = [[value, "east" if value < 4 else "west"] for value in range(1, 6)]
            new_rows = [[value, "east" if value < 4 else "west", None, None] for value in ids]
            new_rows.append([6, "north", 40, "新列"])
            cases = [
                ("old_schema", f"SELECT id, region FROM {snapshot}", old_rows, 1, 0),
                ("evolved_schema", f"SELECT id, market, bonus, note FROM {evolved}", new_rows, 1, 0),
                ("evolved_filter", f"SELECT id, bonus FROM {evolved} WHERE bonus > id", [[6, 40]], 1, 0),
                ("evolved_sum", f"SELECT sum(bonus) FROM {evolved}", [[40]], 2, 1),
            ]
            evolution = {"snapshot_id": evolved_snapshot, "data_files_before": len(old_files),
                         "data_files_after": len(files), "queries": []}
            for name, sql, expected, stages, consumers in cases:
                baseline[name] = execute(java, sql)
                if sorted(baseline[name][1]) != expected:
                    raise RuntimeError(f"{name}: unexpected Java rows {baseline[name]}")
                evolution["queries"].append(run((name, sql, stages, consumers)))
        if args.identity_partitions:
            partition_table = f"{catalog_schema}.{table_name}_identity"
            first_zone, second_zone = ("north", "south") if args.ascii_partition_paths else ("上海", "")
            execute(java, f"CREATE TABLE {partition_table} (id BIGINT, zone VARCHAR, amount BIGINT) "
                          "WITH (format_version=2, partitioning=ARRAY['zone','amount'])")
            for rows in (f"(1,'{first_zone}',10),(4,'{first_zone}',10)", f"(2,'{second_zone}',-1)", "(3,NULL,NULL)"):
                execute(java, f"INSERT INTO {partition_table} VALUES {rows}")
            _, files = execute(java, f'SELECT count(*) FROM {catalog_schema}."{table_name}_identity$files"')
            _, snapshots = execute(java, f'SELECT snapshot_id FROM {catalog_schema}."{table_name}_identity$snapshots" '
                                         "ORDER BY committed_at DESC LIMIT 1")
            if files != [[3]] or len(snapshots) != 1:
                raise RuntimeError(f"Expected three partition files in the current snapshot: {files}")
            target = f"{partition_table} FOR VERSION AS OF {snapshots[0][0]}"
            partitioned = {"snapshot_id": snapshots[0][0], "data_files": files[0][0], "queries": []}
            cases = [
                ("partition_projection", f"SELECT id, zone, amount FROM {target}",
                 [[1, first_zone, 10], [2, second_zone, -1], [3, None, None], [4, first_zone, 10]], 1, 0, False),
                ("partition_equal", f"SELECT id, zone, amount FROM {target} WHERE zone = '{first_zone}'",
                 [[1, first_zone, 10], [4, first_zone, 10]], 1, 0, True),
                ("partition_null", f"SELECT id, zone, amount FROM {target} WHERE zone IS NULL",
                 [[3, None, None]], 1, 0, True),
                ("partition_bigint_equal", f"SELECT id, zone, amount FROM {target} WHERE amount = BIGINT '-1'",
                 [[2, second_zone, -1]], 1, 0, True),
                ("partition_sum", f"SELECT sum(amount) FROM {target}", [[19]], 2, 1, False),
            ]
            for name, sql, expected, stages, consumers, single_partition in cases:
                baseline[name] = execute(java, sql)
                if sorted(baseline[name][1]) != expected:
                    raise RuntimeError(f"{name}: unexpected Java rows {baseline[name]}")
                partitioned["queries"].append(run((name, sql, stages, consumers), single_partition))
    with args.output.open("x") as output:
        report = {"snapshot_id": snapshot_id, "worker_endpoints": endpoints, "queries": results}
        if args.ranking_window:
            report.update(windows=windows, window_rejection=window_rejection)
        if limits:
            report["limits"] = limits
        if unions:
            report["union_aggregations"] = unions
            report["set_operations"] = sets
        if booleans:
            report["iceberg_boolean"] = booleans
        if namespaces:
            report["network_namespaces"] = namespaces
        if tls_checks:
            report["tls_checks"] = tls_checks
        if read_only:
            report["read_only_checks"] = read_only
        if worker_loss:
            report["worker_loss"] = worker_loss
        if s3_data_files:
            report["s3_data_files"] = s3_data_files
        if deletion:
            report["position_delete"] = deletion
        if evolution:
            report["schema_evolution"] = evolution
        if partitioned:
            report["identity_partitions"] = partitioned
        json.dump(report, output, indent=2)
        output.write("\n")
    for result in (*results, *windows, *limits, *unions):
        print(f"{result['name']}: {result['query_id']}, {len(result['rows'])} rows")
    if args.ranking_window:
        print(f"window_lag_rejection: {window_rejection['query_id']}, {window_rejection['error']}")
    if worker_loss:
        print(f"worker_loss: {worker_loss['query_id']} failed with {worker_loss['error']}, "
              f"{worker_loss['recovered_query']['query_id']} recovered")
    if deletion:
        for result in deletion["queries"]:
            print(f"position_delete/{result['name']}: {result['query_id']}, {len(result['rows'])} rows")
    if evolution:
        for result in evolution["queries"]:
            print(f"schema_evolution/{result['name']}: {result['query_id']}, {len(result['rows'])} rows")
    if partitioned:
        for result in partitioned["queries"]:
            print(f"identity_partitions/{result['name']}: {result['query_id']}, {len(result['rows'])} rows")
    if booleans:
        for result in booleans["queries"]:
            print(f"iceberg_boolean/{result['name']}: {result['query_id']}, {len(result['rows'])} rows")


if __name__ == "__main__":
    main()
