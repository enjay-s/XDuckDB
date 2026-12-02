"""在同一 Iceberg 快照上对照扫描、聚合及双路 HASH 交换的分区 Join。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import time

from verify import execute, fetch
from verify_native_scan import run_query, start_worker


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", required=True)
    parser.add_argument("--warehouse", type=Path, required=True)
    parser.add_argument("--coordinator-port", type=int, required=True)
    parser.add_argument("--environment", required=True)
    parser.add_argument("--catalog-id", default="lake:normal:default")
    parser.add_argument("--java-endpoint", required=True)
    parser.add_argument("--table", required=True, help="包含 BIGINT id、amount 的 Iceberg 测试表")
    parser.add_argument("--varchar-column", help="在同一快照上加验给定 VARCHAR 列和 BIGINT id")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*){2}", args.table):
        parser.error("Expected an unquoted catalog.schema.table")
    if args.varchar_column and not re.fullmatch(r"[a-z][a-z0-9_]*", args.varchar_column):
        parser.error("Expected an unquoted VARCHAR column")
    if args.output.exists() or not os.environ.get("XDUCKDB_TRINO_SHARED_SECRET"):
        parser.error("An unused output path and a local Trino shared secret are required")

    java = args.java_endpoint.rstrip("/")
    native = f"http://127.0.0.1:{args.coordinator_port}"
    table = args.table
    catalog_schema, name = table.rsplit(".", 1)
    snapshot_query = f'SELECT snapshot_id FROM {catalog_schema}."{name}$snapshots" ORDER BY committed_at DESC LIMIT 1'
    _, before = execute(java, snapshot_query)
    if len(before) != 1 or not isinstance(before[0][0], int):
        raise RuntimeError("Fixture has no Iceberg snapshot")
    snapshot_id = before[0][0]
    snapshot = f"{table} FOR VERSION AS OF {snapshot_id}"
    cases = [
        ("projection", f"SELECT amount, id FROM {snapshot}", 1, 0),
        ("filter", f"SELECT amount, id FROM {snapshot} WHERE amount > id", 1, 0),
        ("grouped_sum", f"SELECT amount, sum(id) FROM {snapshot} GROUP BY amount", 2, 2),
        ("global_sum", f"SELECT sum(id) FROM {snapshot}", 2, 1),
        ("partitioned_join", f"SELECT a.id, b.id FROM {snapshot} a JOIN {snapshot} b ON a.amount = b.amount", 3, 2),
    ]
    if args.varchar_column:
        cases.append(("varchar_projection", f"SELECT {args.varchar_column}, id FROM {snapshot}", 1, 0))
    sessions = {"partitioned_join": "join_distribution_type=PARTITIONED"}
    baseline = {name: execute(java, sql, sessions.get(name)) for name, sql, _, _ in cases}

    nodes = ("native-a", "native-b")
    with ExitStack() as stack:
        ports = [start_worker(stack, args, node) for node in nodes]
        uris = {f"http://127.0.0.1:{port}" for port in ports}
        deadline = time.monotonic() + 45
        announced_at = None
        while True:
            now = time.monotonic()
            if set(fetch(native + "/v1/announce")) == uris:
                if announced_at is None:
                    announced_at = now
                # Coordinator 的节点状态刷新间隔为 5 秒。
                if now - announced_at >= 6:
                    break
            else:
                announced_at = None
            if now >= deadline:
                raise TimeoutError("Native discovery did not settle on the two fixture processes")
            time.sleep(1)

        def run(case):
            name, sql, stages, consumers = case
            java_query, expected = baseline[name]
            result = run_query(native, sql, sessions.get(name))
            tasks = result["tasks"]
            if sorted(result["rows"], key=repr) != sorted(expected, key=repr):
                raise RuntimeError(f"{name}: Native rows differ from Java {java_query}")
            if {task[2] for task in tasks} != set(nodes) or any(task[3] != "FINISHED" for task in tasks):
                raise RuntimeError(f"{name}: unexpected task placement or state {tasks}")
            if len({task[0] for task in tasks}) != stages or len(result["exchange_consumers"]) != consumers:
                raise RuntimeError(f"{name}: unexpected stage or exchange consumer count")
            if consumers and {producer[1] for producer in result["exchange_producers"]} != set(nodes):
                raise RuntimeError(f"{name}: both leaf processes must produce rows")
            if name == "partitioned_join":
                output_stage = result["output_stage"]
                expected_producers = {
                    (task[1], task[2]) for task in tasks if task[0] != output_stage
                }
                actual_producers = {(task[0], task[1]) for task in result["exchange_producers"]}
                expected_consumers = {(task[1], task[2]) for task in tasks if task[0] == output_stage}
                actual_consumers = {(task[0], task[1]) for task in result["exchange_consumers"]}
                if len(tasks) != 6 or actual_producers != expected_producers or actual_consumers != expected_consumers:
                    raise RuntimeError(f"{name}: expected both workers on all stages with two producing branches: {result}")
            return {"name": name, "sql": sql, "java_query_id": java_query, "expected": expected, **result}

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(run, cases))

    _, after = execute(java, snapshot_query)
    if after != before:
        raise RuntimeError("Iceberg snapshot changed during the differential run")
    with args.output.open("x") as output:
        json.dump({"snapshot_id": snapshot_id, "queries": results}, output, indent=2)
        output.write("\n")
    for result in results:
        print(f"{result['name']}: {result['query_id']}, {len(result['rows'])} rows")


if __name__ == "__main__":
    main()
