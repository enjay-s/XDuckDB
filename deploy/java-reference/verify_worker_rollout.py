"""在原版 Trino 484 的只读 Iceberg 测试集群逐台替换 XDuckDB。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
from datetime import datetime, timezone
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
from threading import Event, Lock, Thread
import time
from types import SimpleNamespace
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen

import run_tpch_iceberg as tpch
from verify_native_scan import start_worker, worker_task_token
from verify_projection_suite import wait_for_worker_nodes


HOST = "127.0.0.1"
NODES = ("native-a", "native-b")
DRAIN_SECONDS = 60
GRACE_SECONDS = 12


class ParquetReadGate:
    """每个节点独立暂停一次 Parquet GET。Java 和另一节点继续访问真实 S3。"""

    def __init__(self):
        """初始化代理锁、暂停事件、释放事件和单次触发的武装状态。"""
        self.lock = Lock()
        self.paused = Event()
        self.release = Event()
        self.armed = False

    def before_get(self, path):
        """在指定 Parquet GET 首次命中时暂停该节点一次，直到测试释放或 60 秒超时，用于制造可控换版 drain 场景。"""
        if not urlsplit(path).path.lower().endswith(".parquet"):
            return
        with self.lock:
            if not self.armed:
                return
            self.armed = False
            self.paused.set()
        if not self.release.wait(DRAIN_SECONDS):
            raise TimeoutError("等待释放测试 Parquet GET 超时")


@contextmanager
def s3_read_endpoint(upstream_port, gate, *, bind_host=HOST, upstream_host=HOST):
    """只代理当前测试对象存储的读请求。保留签名头，响应体流式转发。"""
    hop_headers = {"connection", "keep-alive", "proxy-connection", "transfer-encoding"}

    class ReadHandler(BaseHTTPRequestHandler):
        """实现 loopback 读请求代理，按测试阶段暂停指定 Parquet GET 并流式转发对象存储响应。"""
        def forward(self):
            """校验代理路径，转发原始请求头和响应体，复制响应并在连接异常时关闭隧道。"""
            if not self.path.startswith("/") or self.path.startswith("//"):
                self.send_error(400)
                return
            upstream = http.client.HTTPConnection(upstream_host, upstream_port, timeout=15)
            try:
                if self.command == "GET":
                    gate.before_get(self.path)
                upstream.request(self.command, self.path, headers={
                    key: value for key, value in self.headers.items() if key.lower() not in hop_headers
                })
                response = upstream.getresponse()
                self.send_response_only(response.status)
                for key, value in response.getheaders():
                    if key.lower() not in hop_headers:
                        self.send_header(key, value)
                self.end_headers()
                if self.command == "GET":
                    shutil.copyfileobj(response, self.wfile, length=64 * 1024)
            except (OSError, http.client.HTTPException):
                self.close_connection = True
            finally:
                upstream.close()

        do_GET = forward
        do_HEAD = forward

        def log_message(self, *_):
            """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
            pass

    with ThreadingHTTPServer((bind_host, 0), ReadHandler) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"{bind_host}:{server.server_port}"
        finally:
            gate.release.set()
            server.shutdown()
            thread.join()


def data_task_statuses(query):
    """从 QueryInfo 提取非 coordinator-only Stage 的 Task 状态。"""
    return [task["taskStatus"] for stage in (query.get("stages") or {}).get("stages", [])
            if not stage["coordinatorOnly"] for task in stage["tasks"]]


def read_task(task, endpoints):
    """读取指定 Worker 的 Task 状态，并携带内部鉴权头。"""
    endpoint = endpoints[task["nodeId"]]
    request = Request(f"{endpoint}/v1/task/{task['taskId']}/status",
                      headers={"X-Trino-Internal-Bearer": worker_task_token()})
    with urlopen(request, timeout=5) as response:
        return json.load(response)


def copy_lineitem(endpoint, table, expected_rows):
    """为每轮停机准备独立 Parquet 文件，保留原 Q6 数据和双 Worker 拆分。"""
    tpch.execute(endpoint, f"CREATE TABLE lake.tpch.{table} WITH (format='PARQUET', format_version=2) "
                           "AS SELECT * FROM lake.tpch.lineitem WHERE orderkey % 2 = 0")
    tpch.execute(endpoint, f"INSERT INTO lake.tpch.{table} SELECT * FROM lake.tpch.lineitem WHERE orderkey % 2 <> 0")
    snapshot = lineitem_snapshot(endpoint, table)
    if snapshot["rows"] != expected_rows or snapshot["files"] < 2:
        raise RuntimeError(f"{table}: 复制后的 Iceberg 行数或文件数不符")
    return snapshot


def lineitem_snapshot(endpoint, table):
    """读取 lineitem 快照 ID、文件数、行数和 Parquet 字节数。"""
    _, snapshots = tpch.execute(endpoint, f'SELECT snapshot_id FROM lake.tpch."{table}$snapshots" '
                                          "ORDER BY committed_at DESC LIMIT 1")
    _, files = tpch.execute(endpoint, f'SELECT count(*), sum(record_count), sum(file_size_in_bytes) '
                                      f'FROM lake.tpch."{table}$files" WHERE content = 0')
    return dict(zip(("files", "rows", "parquet_bytes"), files[0]), snapshot=snapshots[0][0])


def wait_for_running_task(endpoint, sql, node, endpoints, gate, query):
    """等待目标 Task 进入运行状态，并处理测试闸门和超时。"""
    deadline = time.monotonic() + 35
    while time.monotonic() < deadline and not query.done():
        if not gate.paused.wait(0.1):
            continue
        for entry in tpch.fetch(endpoint + "/v1/query?state=RUNNING"):
            if entry["query"] != sql:
                continue
            try:
                info = tpch.fetch(f"{endpoint}/v1/query/{entry['queryId']}")
                tasks = data_task_statuses(info)
                stages = (info.get("stages") or {}).get("stages", [])
                scan_tasks = {
                    item["taskStatus"]["taskId"] for stage in stages if stage.get("plan") and any(
                        plan_node["type"] == "tableScan"
                        for plan_node in tpch.summarize_fragment(stage["plan"])["nodes"]
                    ) for item in stage["tasks"]
                }
                if info["state"] == "RUNNING" and {task["nodeId"] for task in tasks} == set(NODES):
                    for task in tasks:
                        if task["taskId"] in scan_tasks and (task["nodeId"], task["state"]) == (node, "RUNNING"):
                            status = read_task(task, endpoints)
                            if (status["state"] == "RUNNING" and status["taskId"] == task["taskId"] and
                                    status["taskInstanceId"] == task["taskInstanceId"]):
                                return info["queryId"], status
            except HTTPError as error:
                if error.code not in (404, 410, 503):
                    raise
        time.sleep(0.1)
    if not gate.paused.is_set():
        raise RuntimeError(f"{node}: 未观察到目标 Worker 读取 Iceberg Parquet")
    raise RuntimeError(f"{node}: 未观察到双 Worker 查询中已登记的 RUNNING 数据 Task")


def wait_for_draining_node(endpoint, stopping, node, survivor):
    """等待节点进入排空状态且在途 Task 达到预期。"""
    deadline = time.monotonic() + 25
    while time.monotonic() < deadline and stopping.poll() is None:
        query_id, rows = tpch.execute(
            endpoint, "SELECT node_id, state FROM system.runtime.nodes WHERE NOT coordinator",
            "query_max_run_time=5s", timeout_seconds=10)
        if dict(rows) == {node: "shutting_down", survivor: "active"}:
            return query_id
        time.sleep(0.2)
    raise RuntimeError(f"{node}: Coordinator 未在旧 Worker 退出前报告排空")


def check_query(endpoint, java, result, endpoints, expected_nodes):
    """执行查询并核对结果、终态、Task 路由和错误分类。"""
    verdict = tpch.compare(java, result)
    query_id = result["query_id"]
    if verdict != "PASS":
        raise RuntimeError(f"{query_id}: {verdict}, {result['error']}")
    info = tpch.fetch(f"{endpoint}/v1/query/{query_id}")
    statuses = data_task_statuses(info)
    data_ids = {task["taskId"] for task in statuses}
    if {task["nodeId"] for task in statuses} != expected_nodes or not any(
            task["exchange_read"] != "0B" for task in result["tasks"] if task["id"] in data_ids):
        raise RuntimeError(f"{query_id}: 数据 Worker 或 Direct Exchange 与预期不符")
    for task in statuses:
        if task["state"] != "FINISHED" or task["self"] != (
                f"{endpoints[task['nodeId']]}/v1/task/{task['taskId']}"):
            raise RuntimeError(f"{query_id}: Task 终态或地址与预期不符")
    return {**tpch.compact_result(result), "data_task_instances": [
        {"task_id": task["taskId"], "node": task["nodeId"], "address": task["self"],
         "instance_id": str(task["taskInstanceId"]), "state": task["state"]} for task in statuses
    ]}


def prepare_rollout(java, source_schema, sql, root, record):
    """建立主快照及两份独立排空输入，校验它们的 Q6 与 Java 一致。"""
    source_table = '"lake"."tpch"."lineitem"'
    if sql.count(source_table) != 1:
        raise ValueError("Trino 484 Q6 应读取唯一的 lineitem 表")
    tables = dict(zip(NODES, ("lineitem_drain_a", "lineitem_drain_b")))
    statements = {node: sql.replace(source_table, f'"lake"."tpch"."{table}"') for node, table in tables.items()}
    fixture = tpch.make_fixture(java, source_schema)
    tpch.write_json(root / "fixture.json", fixture)
    copies = {table: copy_lineitem(java, table, fixture["lineitem"]["rows"]) for table in tables.values()}
    tpch.write_json(root / "drain-fixture.json", copies)
    reference = tpch.run_sql(java, sql)
    if reference["state"] != "FINISHED" or not reference["final_query_info"] or reference["row_count"] != 1:
        raise RuntimeError(f"{reference['query_id']}: Java Q6 基线失败")
    record("java_baseline", query_id=reference["query_id"], columns=reference["columns"], rows=reference["rows"])
    for node, statement in statements.items():
        result = tpch.run_sql(java, statement)
        if (result["state"] != "FINISHED" or not result["final_query_info"] or
                (result["columns"], result["rows"]) != (reference["columns"], reference["rows"])):
            raise RuntimeError(f"{result['query_id']}: 测试副本与 Java Q6 基线不一致")
        record("java_drain_baseline", node=node, query_id=result["query_id"], columns=result["columns"],
               rows=result["rows"], table=tables[node])
    return fixture, copies, reference, statements


def check_snapshots(java, fixture, copies, record):
    """回读 Iceberg 快照和文件统计，确认停机前后数据一致。"""
    tpch.verify_fixture(java, fixture)
    for table, snapshot in copies.items():
        if lineitem_snapshot(java, table) != snapshot:
            raise RuntimeError(f"{table}: 演练期间 Iceberg 副本发生变化")
    record("snapshots_verified", tables=len(fixture), drain_tables=len(copies))


def exercise_rollout(native, endpoints, gates, reference, sql, drain_sql, start, stop, record):
    """stop 返回可轮询的等待句柄和最终退出码读取函数，start 登记替代制品。"""
    def verify(phase, result, nodes):
        """运行验证流程并核对结果、路由、制品或生命周期状态。"""
        evidence = check_query(native, reference, result, endpoints, set(nodes))
        record(phase, **evidence)
        return evidence

    old_exits = {}
    wait_for_worker_nodes(native, set(NODES), settle=6)
    verify("before_rollout", tpch.run_sql(native, sql), NODES)
    for node, survivor in zip(NODES, reversed(NODES)):
        gate = gates[node]
        with gate.lock:
            gate.armed = True
        with ThreadPoolExecutor(max_workers=1) as pool:
            inflight = pool.submit(tpch.run_sql, native, drain_sql[node])
            try:
                query_id, status = wait_for_running_task(native, drain_sql[node], node, endpoints, gate, inflight)
                stopping, exit_code = stop(node)
                task_id, instance = status["taskId"], status["taskInstanceId"]
                record("sigterm", query_id=query_id, node=node, task_id=task_id, instance_id=str(instance))
                observation = wait_for_draining_node(native, stopping, node, survivor)
                if tpch.fetch(endpoints[node] + "/v1/info")["state"] != "SHUTTING_DOWN":
                    raise RuntimeError(f"{node}: Worker 未报告 SHUTTING_DOWN")
                running = read_task(status, endpoints)
                if inflight.done() or (running["state"], running["taskInstanceId"]) != ("RUNNING", instance):
                    raise RuntimeError(f"{task_id}: 摘除后未读到原 RUNNING 实例")
                record("coordinator_excluded", query_id=query_id, observation_query_id=observation, node=node,
                       task_id=task_id, instance_id=str(instance), task_state=running["state"])
                verify("while_draining", tpch.run_sql(native, drain_sql[node], time_limit=30), (survivor,))
                running = read_task(status, endpoints)
                if (stopping.poll() is not None or inflight.done() or
                        (running["state"], running["taskInstanceId"]) != ("RUNNING", instance)):
                    raise RuntimeError(f"{task_id}: 释放测试读取前，原 Worker 或查询已经退出")
                record("releasing_parquet_read", query_id=query_id, node=node, task_id=task_id,
                       instance_id=str(instance), task_state=running["state"])
            finally:
                gate.release.set()
            result = inflight.result(timeout=75)
            if result["query_id"] != query_id:
                raise RuntimeError("在途查询 ID 变化")
            evidence = verify("inflight", result, NODES)
            if not any(task["task_id"] == task_id and task["instance_id"] == str(instance)
                       for task in evidence["data_task_instances"]):
                raise RuntimeError(f"{task_id}: 终态 Task 实例变化")
        old_exits[node] = exit_code()
        record("old_worker_exited", node=node, exit_code=old_exits[node])
        if old_exits[node] != 0:
            raise RuntimeError(f"{node}: 旧 Worker 未正常排空")
        start(node, 1)
        wait_for_worker_nodes(native, set(NODES), settle=6)
        verify("after_replacement", tpch.run_sql(native, sql), NODES)
    return old_exits


def main():
    """解析集群、节点、排空和输出参数，执行逐台替换或回滚演练并校验查询连续性与退出状态。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trino-server", type=Path, required=True, help="已解压的原版 Trino 484")
    parser.add_argument("--trino-source", type=Path, required=True, help="含官方 484 提交与 Q6 SQL 的仓库")
    parser.add_argument("--old-worker", type=Path, required=True, help="开始演练时运行的 Worker 二进制")
    parser.add_argument("--worker", type=Path, required=True, help="逐台替换时使用的 Worker 二进制")
    parser.add_argument("--duckdb-library-sha256", required=True, help="新旧 Worker 共用的 DuckDB 动态库指纹")
    parser.add_argument("--seaweedfs", type=Path, required=True, help="公开 SeaweedFS 4.57 weed")
    parser.add_argument("--httpfs", type=Path, required=True, help="与 DuckDB 版本匹配的公开 httpfs")
    parser.add_argument("--source-schema", choices=("tiny", "sf1"), default="tiny", help="公开 TPC-H 生成数据量")
    parser.add_argument("--output-dir", type=Path, required=True, help="本轮尚未创建的私有运行目录")
    args = parser.parse_args()
    launcher = args.trino_server.resolve() / "bin/launcher"
    trino_jar = launcher.parent.parent / "lib/io.trino_trino-main-484.jar"
    binaries = [path.resolve() for path in (args.old_worker, args.worker)]
    weed, httpfs = args.seaweedfs.resolve(), args.httpfs.resolve()
    if not all(os.access(path, os.X_OK) and path.is_file() for path in (launcher, weed, *binaries)):
        parser.error("需要可执行的 Trino launcher、weed 和两版 Worker")
    if not trino_jar.is_file() or not httpfs.is_file():
        parser.error("需要 Trino 484 主 JAR 与 httpfs 扩展")
    library = args.duckdb_library_sha256
    if len(library) != 64 or any(char not in "0123456789abcdef" for char in library):
        parser.error("--duckdb-library-sha256 需要 64 个小写十六进制字符")
    digests = [tpch.sha256(path) for path in binaries]
    if len(set(digests)) != 2:
        parser.error("演练需要不同的新旧 Worker 制品")
    scale = "0.01" if args.source_schema == "tiny" else "1"
    _, template, sql = next(case for case in tpch.source_queries(tpch.TRINO_484, args.trino_source, scale)
                            if case[0] == "q06")
    root = args.output_dir.resolve()
    root.mkdir(parents=True, mode=0o700)
    warehouse = root / "warehouse"
    warehouse.mkdir()
    tpch.write_json(root / "identity.json", {
        "trino_commit": tpch.TRINO_484, "trino_jar_sha256": tpch.sha256(trino_jar),
        "worker_sha256": dict(zip(("old", "new"), digests)), "duckdb_library_sha256": library,
        "seaweedfs_sha256": tpch.sha256(weed), "httpfs_sha256": tpch.sha256(httpfs),
        "java": subprocess.check_output(["java", "-version"], stderr=subprocess.STDOUT, text=True).splitlines()[0],
        "worker_checkout_head": subprocess.check_output(
            ["git", "-C", str(Path(__file__).resolve().parents[2]), "rev-parse", "HEAD"], text=True
        ).strip(),
        "runner_sha256": {name: tpch.sha256(Path(__file__).with_name(name)) for name in (
            Path(__file__).name, "run_tpch_iceberg.py", "run_local_iceberg.py", "run_iceberg_benchmark.py",
            "verify_native_scan.py", "verify_projection_suite.py", "runtime_artifacts.py", "verify.py")},
        "source_schema": args.source_schema, "template_sha256": template, "sql": sql,
        "drain_seconds": DRAIN_SECONDS, "grace_seconds": GRACE_SECONDS, "cpus": sorted(os.sched_getaffinity(0)),
        "worker_settings": {key: os.environ.get("XDUCKDB_" + key) for key in (
            "SCAN_AGGREGATION", "FINAL_AGGREGATION", "JOIN_PIPELINE", "EXCHANGE_PREFETCH",
            "MAX_ACTIVE_TASKS", "EXCHANGE_REQUEST_BYTES", "HASH_OUTPUT_BUFFER_BYTES",
            "DUCKDB_MEMORY_BYTES", "DUCKDB_SPILL_BYTES", "EXCHANGE_MEMORY_BYTES",
            "QUERY_MAX_MEMORY_PER_NODE_BYTES", "DUCKDB_ASYNC_THREADS")},
    })
    os.environ["XDUCKDB_TRINO_SHARED_SECRET"] = secrets.token_urlsafe(32)
    os.environ.pop("XDUCKDB_FIXTURE_CA", None)
    java_port, java_a, java_b, native_port, port_a, port_b = tpch.choose_ports([HOST] * 6)
    java, native = (f"http://{HOST}:{port}" for port in (java_port, native_port))
    ports = dict(zip(NODES, (port_a, port_b)))
    processes = {}
    started = time.monotonic()

    with (root / "timeline.jsonl").open("x", buffering=1) as timeline, ExitStack() as stack:
        def record(phase, **fields):
            """记录一次命令、状态或证据到结构化结果文件。"""
            event = {"phase": phase, "at": datetime.now(timezone.utc).isoformat(),
                     "elapsed_seconds": round(time.monotonic() - started, 3), **fields}
            timeline.write(json.dumps(event, ensure_ascii=False) + "\n")
            print(phase, fields.get("query_id", ""), flush=True)

        catalog = tpch.start_object_store(stack, root, weed, HOST, os.environ, httpfs)
        upstream = int(os.environ["XDUCKDB_S3_ENDPOINT"].rsplit(":", 1)[1])
        gates = {node: ParquetReadGate() for node in NODES}
        proxy = {node: stack.enter_context(s3_read_endpoint(upstream, gates[node])) for node in NODES}
        reference_catalog = {"tpch": "connector.name=tpch\ntpch.double-type-mapping=DECIMAL\ntpch.splits-per-node=2\n"}
        for name, port in (("java-coordinator", java_port), ("java-a", java_a), ("java-b", java_b),
                           ("native-coordinator", native_port)):
            is_native = name == "native-coordinator"
            tpch.start_trino(stack, launcher, root / name, port, name.endswith("coordinator"),
                             "discovery.type=ANNOUNCE\n" if is_native else f"discovery.uri={java}\n",
                             catalog, os.environ, read_only=is_native,
                             extra_catalogs=None if is_native else reference_catalog)
        tpch.wait_for_coordinator(java, root / "java-coordinator")
        tpch.wait_for_coordinator(native, root / "native-coordinator")
        wait_for_worker_nodes(java, {"java-a", "java-b"}, settle=2)
        fixture, copies, java_result, drain_sql = prepare_rollout(java, args.source_schema, sql, root, record)
        tpch.write_json(root / "drain-queries.json", drain_sql)

        def start(node, generation):
            """启动受控进程或 HTTP 服务，并返回访问端点。"""
            worker_args = SimpleNamespace(
                worker=str(binaries[generation]), catalog_id="lake:normal:default", warehouse=warehouse,
                coordinator_port=native_port, environment=tpch.ENVIRONMENT, spill_root=root / "spill" / str(generation),
                worker_environment={"XDUCKDB_S3_ENDPOINT": proxy[node],
                                    "XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS": str(DRAIN_SECONDS),
                                    "XDUCKDB_SHUTDOWN_GRACE_SECONDS": str(GRACE_SECONDS)})
            process, port = start_worker(stack, worker_args, node, listen_port=ports[node])
            digest = tpch.sha256(Path(f"/proc/{process.pid}/exe"))
            actual_library = tpch.loaded_duckdb_sha256(process.pid)
            if (port, digest, actual_library) != (ports[node], digests[generation], library):
                raise RuntimeError(f"{node}: 端口、实际可执行文件或 DuckDB 动态库与输入不符")
            processes[node] = process
            record("worker_started", node=node, generation=generation, port=port,
                   worker_sha256=digest, duckdb_library_sha256=actual_library)

        def stop(node):
            """停止外部进程，优先优雅退出，超时后按合同强制终止。"""
            process = processes[node]
            process.terminate()
            return process, lambda: process.wait(timeout=DRAIN_SECONDS + GRACE_SECONDS + 15)

        endpoints = {node: f"http://{HOST}:{port}" for node, port in ports.items()}
        for node in NODES:
            start(node, 0)
        old_exits = exercise_rollout(native, endpoints, gates, java_result, sql, drain_sql, start, stop, record)
        check_snapshots(java, fixture, copies, record)

    exits = {node: process.returncode for node, process in processes.items()}
    cleanup = {"old_worker_exit_codes": old_exits, "new_worker_exit_codes": exits,
               "spill_files": sum(path.is_file() for path in (root / "spill").rglob("*")),
               "temporary_s3_credentials": len(list(root.glob("s3-auth-*")))}
    if exits != dict.fromkeys(NODES, 0) or cleanup["spill_files"] or cleanup["temporary_s3_credentials"]:
        raise RuntimeError(f"演练结束后仍有未回收的资源: {cleanup}")
    tpch.write_json(root / "result.json", {"status": "PASS", "native_queries": 7, **cleanup})


if __name__ == "__main__":
    main()
