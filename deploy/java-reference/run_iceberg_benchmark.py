"""在相同 CPU 绑定和 Iceberg 快照上逐对测量 Java Worker 与 XDuckDB。"""

import argparse
from collections import Counter
from contextlib import ExitStack, contextmanager
import hashlib
import json
import math
import os
from pathlib import Path
import secrets
import statistics
from types import SimpleNamespace
import time

from run_local_iceberg import ENVIRONMENT, choose_ports, initialize_catalog, sha256, start_trino, wait_for_coordinator
from verify import execute, fetch
from verify_native_scan import start_worker
from verify_projection_suite import query_tasks, wait_for_worker_nodes


@contextmanager
def launch_on(cpus):
    """临时把当前进程亲和性限定到给定 CPU 集合，上下文退出时恢复原始亲和性，用于受控配对性能测量。"""
    previous = os.sched_getaffinity(0)
    os.sched_setaffinity(0, cpus)
    try:
        yield
    finally:
        os.sched_setaffinity(0, previous)


def process_cpu(pids):
    """汇总给定 PID 组的 /proc CPU ticks 并换算为秒；进程消失或字段不可读时直接抛出错误，不补零。"""
    ticks = 0
    for pid in pids:
        # /proc stat 的 comm 可能含空格，字段号从最后一个右括号之后计算。
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        ticks += int(fields[11]) + int(fields[12])
    return ticks / os.sysconf("SC_CLK_TCK")


def process_memory(pids):
    """读取每个 PID 的 VmHWM 峰值 RSS，单位为 KiB；缺少状态行或进程已退出时失败，不猜测内存值。"""
    return [int(next(line.split()[1] for line in Path(f"/proc/{pid}/status").read_text().splitlines()
                     if line.startswith("VmHWM:"))) for pid in pids]


def measure(endpoint, sql, pids, nodes, expected_stage_count):
    """执行一次 SQL，记录墙钟、Worker CPU、Task 落点、Stage 和 Exchange 读取，并校验查询到达预期终态。"""
    cpu_start = process_cpu(pids)
    start = time.monotonic()
    query_id, rows = execute(endpoint, sql)
    elapsed = time.monotonic() - start
    cpu = process_cpu(pids) - cpu_start
    info = fetch(f"{endpoint}/v1/query/{query_id}")
    tasks = query_tasks(info)
    if info["state"] != "FINISHED" or {t["nodeId"] for t in tasks} != nodes or any(t["state"] != "FINISHED" for t in tasks):
        raise RuntimeError(f"{query_id}: expected all tasks finished on the two configured Workers")
    stages = info["stages"]["stages"]
    if len(stages) < expected_stage_count:
        raise RuntimeError(f"{query_id}: expected at least {expected_stage_count} stages")
    bytes_read = [task["stats"]["internalNetworkInputDataSize"]
                  for stage in stages for task in stage["tasks"]
                  if task["stats"]["internalNetworkInputDataSize"] != "0B"]
    if expected_stage_count > 1 and not bytes_read:
        raise RuntimeError(f"{query_id}: no observed stage exchange")
    return rows, {
        "query_id": query_id, "wall_ms": elapsed * 1000, "worker_cpu_seconds": cpu,
        "stage_count": len(stages), "exchange_reads": bytes_read,
        "tasks": sorted([t["taskId"], t["nodeId"], t["state"]] for t in tasks),
    }


def compare_cases(topologies, cases, warmups, samples, evidence):
    """交替执行 Java 和 Native 的预热与样本，校验行集多重集一致，再输出中位数、P95 和 Worker CPU 摘要。"""
    results = {}
    for name, sql, stage_count in cases:
        pairs = []
        for trial in range(warmups + samples):
            order = ("java", "native") if trial % 2 == 0 else ("native", "java")
            pair = {"order": list(order)}
            rows = {}
            for engine in order:
                endpoint, pids, nodes = topologies[engine]
                rows[engine], pair[engine] = measure(endpoint, sql, pids, nodes, stage_count)
            if Counter(map(tuple, rows["java"])) != Counter(map(tuple, rows["native"])):
                raise RuntimeError(f"{name}: Java and Native results differ")
            normalized = json.dumps(sorted(rows["java"], key=repr), separators=(",", ":"))
            pair["row_count"] = len(rows["java"])
            pair["rowset_sha256"] = hashlib.sha256(normalized.encode()).hexdigest()
            if trial >= warmups:
                pairs.append(pair)
        summary = {}
        for engine in topologies:
            times = sorted(pair[engine]["wall_ms"] for pair in pairs)
            summary[engine] = {
                "wall_p50_ms": statistics.median(times),
                "wall_p95_ms": times[math.ceil(0.95 * len(times)) - 1],
                "mean_worker_cpu_seconds": statistics.mean(pair[engine]["worker_cpu_seconds"] for pair in pairs),
            }
        results[name] = {"sql": sql, "pairs": pairs, "summary": summary}
        evidence.write(json.dumps({"case": name, **results[name]}) + "\n")
        evidence.flush()
        print(name, json.dumps(summary), flush=True)
    return results


def main():
    """解析拓扑、CPU 亲和性、预热和样本参数，执行配对性能测量并写出中位数、P95 与 CPU 证据。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trino-server", type=Path, required=True)
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--cpus", nargs=4, type=int, required=True,
                        metavar=("COORDINATOR", "CLIENT", "WORKER_A", "WORKER_B"))
    parser.add_argument("--rows", type=int, default=1_000_000)
    parser.add_argument("--warmups", type=int, default=2)
    parser.add_argument("--samples", type=int, default=12)
    args = parser.parse_args()
    if not 100_000 <= args.rows <= 4_000_000 or args.rows % 4 or args.warmups < 1 or args.samples < 2:
        parser.error("行数须在 100000 至 4000000 且能被 4 整除，至少一轮预热和两组样本")
    if len(set(args.cpus)) != 4 or not set(args.cpus) <= os.sched_getaffinity(0):
        parser.error("需要四个不同且当前进程可用的逻辑 CPU")
    coord_cpu, client_cpu, *worker_cpus = args.cpus
    server = args.trino_server.resolve()
    worker = args.worker.resolve()
    launcher = server / "bin/launcher"
    if not os.access(launcher, os.X_OK) or not os.access(worker, os.X_OK):
        parser.error("需要可执行的 Trino launcher 与 XDuckDB Worker")
    if not list((server / "plugin/iceberg").glob("sqlite-jdbc-*.jar")):
        parser.error("Trino Iceberg 插件目录需要 SQLite JDBC")
    root = args.output_dir.resolve()
    root.mkdir(parents=True)
    warehouse = root / "warehouse"
    warehouse.mkdir()
    initialize_catalog(root / "catalog.sqlite")
    catalog = (
        "connector.name=iceberg\niceberg.catalog.type=jdbc\niceberg.jdbc-catalog.catalog-name=fixture\n"
        "iceberg.jdbc-catalog.driver-class=org.sqlite.JDBC\n"
        f"iceberg.jdbc-catalog.connection-url=jdbc:sqlite:{root / 'catalog.sqlite'}\n"
        "iceberg.jdbc-catalog.default-warehouse-dir=local:///lake\niceberg.jdbc-catalog.schema-version=V0\n"
        f"fs.local.enabled=true\nlocal.location={warehouse}\n"
    )
    os.environ["XDUCKDB_TRINO_SHARED_SECRET"] = secrets.token_urlsafe(32)
    for name in ("XDUCKDB_S3_PREFIX", "XDUCKDB_HTTPFS_EXTENSION"):
        os.environ.pop(name, None)
    java_port, java_a, java_b, native_port = choose_ports(["127.0.0.1"] * 4)
    java = f"http://127.0.0.1:{java_port}"
    native = f"http://127.0.0.1:{native_port}"
    discovery = f"discovery.uri={java}\n"
    java_pids = []
    native_pids = []
    with launch_on({client_cpu}), ExitStack() as stack:
        for name, port, cpu in [("java-coordinator", java_port, coord_cpu),
                               ("java-a", java_a, worker_cpus[0]), ("java-b", java_b, worker_cpus[1])]:
            directory = root / name
            with launch_on({cpu}):
                start_trino(stack, launcher, directory, port, name == "java-coordinator", discovery, catalog, os.environ)
            if name != "java-coordinator":
                java_pids.append(int((directory / "data/var/run/launcher.pid").read_text()))
        with launch_on({coord_cpu}):
            start_trino(stack, launcher, root / "native-coordinator", native_port, True, "discovery.type=ANNOUNCE\n",
                        catalog, os.environ, read_only=True)
        wait_for_coordinator(java, root / "java-coordinator")
        wait_for_coordinator(native, root / "native-coordinator")
        java_nodes = {"java-a", "java-b"}
        native_nodes = {"native-a", "native-b"}
        wait_for_worker_nodes(java, java_nodes, settle=2)
        execute(java, "CREATE SCHEMA lake.bench")
        execute(java, "CREATE TABLE lake.bench.rows (id BIGINT, cutoff BIGINT, key_low BIGINT, key_high BIGINT) "
                      "WITH (format_version=2, format='PARQUET')")
        chunk = args.rows // 4
        for batch in range(4):
            execute(java, f"INSERT INTO lake.bench.rows SELECT id, BIGINT '{args.rows - 1000}', "
                          f"id % 64, id % 16384 FROM UNNEST(sequence(1, {(chunk + 999) // 1000})) AS x(block) "
                          "CROSS JOIN UNNEST(sequence(1, 1000)) AS y(offset_in_block) "
                          f"CROSS JOIN LATERAL (SELECT (BIGINT '{batch * chunk}' + "
                          "(block - 1) * BIGINT '1000' + offset_in_block) AS id) "
                          f"WHERE id <= BIGINT '{(batch + 1) * chunk}'")
        _, size = execute(java, 'SELECT count(*), sum(record_count), sum(file_size_in_bytes) FROM lake.bench."rows$files"')
        if size[0][0] < 4 or size[0][1] != args.rows:
            raise RuntimeError(f"Unexpected benchmark dataset size: {size}")
        _, snapshots = execute(java, 'SELECT snapshot_id FROM lake.bench."rows$snapshots" ORDER BY committed_at DESC LIMIT 1')
        snapshot = snapshots[0][0]
        table = f"lake.bench.rows FOR VERSION AS OF {snapshot}"
        native_args = SimpleNamespace(worker=str(worker), catalog_id="lake:normal:default", warehouse=warehouse,
                                      coordinator_port=native_port, environment=ENVIRONMENT)
        for node, cpu in zip(("native-a", "native-b"), worker_cpus):
            with launch_on({cpu}):
                process, _ = start_worker(stack, native_args, node)
            native_pids.append(process.pid)
        wait_for_worker_nodes(native, native_nodes, settle=6)
        for pids in (java_pids, native_pids):
            if [os.sched_getaffinity(pid) for pid in pids] != [{cpu} for cpu in worker_cpus]:
                raise RuntimeError("Workers did not inherit matching CPU affinity")
        cases = [
            ("column_comparison", f"SELECT id, cutoff FROM {table} WHERE id > cutoff", 1),
            ("global_sum", f"SELECT sum(id) FROM {table}", 2),
            ("group_sum_64", f"SELECT key_low, sum(id) FROM {table} GROUP BY key_low", 2),
            ("group_sum_16384", f"SELECT key_high, sum(id) FROM {table} GROUP BY key_high", 2),
        ]
        topologies = {"java": (java, java_pids, java_nodes), "native": (native, native_pids, native_nodes)}
        with (root / "cases.jsonl").open("x") as evidence:
            results = compare_cases(topologies, cases, args.warmups, args.samples, evidence)
        report = {
            "trino": "484", "worker_sha256": sha256(worker), "snapshot": snapshot, "files": size[0][0],
            "rows": size[0][1], "parquet_bytes": size[0][2], "cpus": args.cpus, "concurrency": 1,
            "warmups_per_engine": args.warmups, "samples_per_engine": args.samples,
            "worker_peak_rss_kib": {"java": process_memory(java_pids), "native": process_memory(native_pids)},
            "java_heap_limit": "1GiB", "native_duckdb_memory_limit": "256MiB",
            "results": results,
        }
        (root / "benchmark.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
