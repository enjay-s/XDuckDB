"""由原版 484 Coordinator 调度两台回环 Native Worker 并消费结果。"""

import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
import os
from pathlib import Path
import select
import subprocess
import time
from urllib.error import HTTPError

from verify import execute, fetch


def start_worker(stack, args, node_id, host="127.0.0.1", listen_port=0, peers="", netns_pid=None):
    env = dict(os.environ, XDUCKDB_WORKER_HOST=host, XDUCKDB_EXCHANGE_PEERS=peers)
    env.update(getattr(args, "worker_environment", {}))
    # 短生命周期的测试拓扑在查询验证结束后才停止，无需跨两个节点轮询周期。
    env.setdefault("XDUCKDB_SHUTDOWN_GRACE_SECONDS", "1")
    env["XDUCKDB_COORDINATOR_HOST"] = getattr(args, "coordinator_host", "127.0.0.1")
    spill_root = getattr(args, "spill_root", None)
    if spill_root:
        spill_directory = spill_root / node_id
        spill_directory.mkdir(mode=0o700, parents=True)
        env["XDUCKDB_DUCKDB_SPILL_DIRECTORY"] = str(spill_directory)
    for key in ("XDUCKDB_TLS_CERTIFICATE", "XDUCKDB_TLS_PRIVATE_KEY", "XDUCKDB_TLS_CA",
                "XDUCKDB_CATALOG_ACCESS_KEY", "XDUCKDB_CATALOG_SECRET_KEY"):
        env.pop(key, None)
    tls = getattr(args, "tls_fixture", None)
    if tls:
        env["XDUCKDB_TLS_CERTIFICATE"] = str(tls / f"{node_id}.pem")
        env["XDUCKDB_TLS_PRIVATE_KEY"] = str(tls / f"{node_id}.key")
        env["XDUCKDB_TLS_CA"] = str(tls / "ca.pem")
    command = [args.worker, str(listen_port), args.catalog_id, str(args.warehouse), str(args.coordinator_port),
               node_id, args.environment]
    if netns_pid is not None:
        command = ["nsenter", f"--net=/proc/{netns_pid}/ns/net", "--", *command]
    worker = subprocess.Popen(
        command,
        stdout=subprocess.PIPE, text=True, env=env,
    )

    def stop():
        if worker.poll() is None:
            worker.terminate()
            try:
                worker.wait(timeout=5)
            except subprocess.TimeoutExpired:
                worker.kill()
                worker.wait()
        worker.stdout.close()

    stack.callback(stop)
    if not select.select([worker.stdout], [], [], 10)[0]:
        raise TimeoutError(f"{node_id} did not bind")
    return worker, int(worker.stdout.readline())


def run_query(endpoint, sql, session=None):
    query_id, actual = execute(endpoint, sql, session)
    query = fetch(endpoint + "/v1/query/" + query_id)
    if query["state"] != "FINISHED":
        raise RuntimeError(f"{query_id}: expected FINISHED, got {query['state']}")
    tasks = []
    task_endpoints = {}
    edges = []
    producers = []
    for stage in query["stages"]["stages"]:
        for item in stage["tasks"]:
            status = item["taskStatus"]
            tasks.append([stage["stageId"], status["taskId"], status["nodeId"], status["state"]])
            task_endpoints[status["taskId"]] = status["self"]
            stats = item["stats"]
            size = stats["internalNetworkInputDataSize"]
            if size != "0B":
                edges.append([status["taskId"], status["nodeId"], size])
            if stage["stageId"] != query["stages"]["outputStageId"] and stats["outputPositions"]:
                producers.append([status["taskId"], status["nodeId"], stats["outputPositions"]])
    return {"query_id": query_id, "rows": actual, "output_stage": query["stages"]["outputStageId"], "tasks": sorted(tasks),
            "task_endpoints": task_endpoints,
            "exchange_consumers": sorted(edges), "exchange_producers": sorted(producers)}


def run_expected_failure(endpoint, sql, expected_error):
    page = fetch(endpoint + "/v1/statement", sql)
    deadline = time.monotonic() + 60
    while page.get("nextUri") and "error" not in page:
        if time.monotonic() >= deadline:
            raise TimeoutError(f"{page['id']}: query did not finish")
        page = fetch(page["nextUri"])
    actual = page.get("error", {}).get("errorName")
    if actual != expected_error:
        raise RuntimeError(f"{page['id']}: expected Trino error {expected_error}, got {actual}")
    return {"query_id": page["id"], "error": actual}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", required=True)
    parser.add_argument("--warehouse", type=Path, required=True)
    parser.add_argument("--coordinator-port", type=int, required=True)
    parser.add_argument("--catalog-id", default="lake:normal:default")
    parser.add_argument("--environment", required=True)
    parser.add_argument("--sql", required=True)
    expected_group = parser.add_mutually_exclusive_group(required=True)
    expected_group.add_argument("--expected", help="Java 基线行集的 JSON 数组")
    expected_group.add_argument("--expected-error", help="Java 基线返回的 Trino errorName")
    parser.add_argument("--parallel-queries", type=int, choices=range(1, 5), default=1)
    parser.add_argument("--stages", type=int, choices=(1, 2), default=1)
    parser.add_argument("--exchange-consumers", type=int, choices=(1, 2), default=1)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not os.environ.get("XDUCKDB_TRINO_SHARED_SECRET"):
        parser.error("Set XDUCKDB_TRINO_SHARED_SECRET from the local fixture configuration")
    if args.output.exists():
        parser.error("Choose an unused output file")
    endpoint = f"http://127.0.0.1:{args.coordinator_port}"
    with ExitStack() as stack:
        ids = ["native-a", "native-b"]
        ports = [start_worker(stack, args, node)[1] for node in ids]
        denied = []
        for port in ports:
            try:
                fetch(f"http://127.0.0.1:{port}/v1/task/local/status")
            except HTTPError as failure:
                denied.append(failure.code)
        if denied != [401, 401]:
            raise RuntimeError("Both worker task endpoints must reject missing internal authentication")
        uris = sorted(f"http://127.0.0.1:{port}" for port in ports)
        for _ in range(30):
            workers = sorted(fetch(endpoint + "/v1/announce"))
            if workers == uris:
                break
            time.sleep(1)
        else:
            raise RuntimeError(f"Expected only the two Native Workers: {workers}")
        if args.expected_error:
            result = run_expected_failure(endpoint, args.sql, args.expected_error)
            with args.output.open("x") as output:
                json.dump({"sql": args.sql, "expected_error": args.expected_error, **result}, output, indent=2)
                output.write("\n")
            print(f"{result['query_id']}: {result['error']}")
            return
        with ThreadPoolExecutor(max_workers=args.parallel_queries) as pool:
            queries = list(pool.map(lambda _: run_query(endpoint, args.sql), range(args.parallel_queries)))
        expected = json.loads(args.expected)
        result = {"sql": args.sql, "expected": expected, "queries": queries, "unauthenticated_status": denied}
        with args.output.open("x") as output:
            json.dump(result, output, indent=2)
            output.write("\n")
        for query in queries:
            tasks = query["tasks"]
            if sorted(query["rows"], key=repr) != sorted(expected, key=repr):
                raise RuntimeError(f"Native result differs from the Java baseline: {query}")
            if {row[2] for row in tasks} != set(ids) or any(row[3] != "FINISHED" for row in tasks):
                raise RuntimeError(f"Expected finished tasks on both Native Workers: {tasks}")
            if len({row[0] for row in tasks}) != args.stages:
                raise RuntimeError(f"Expected {args.stages} stages: {tasks}")
            if args.stages > 1:
                consumers = query["exchange_consumers"]
                producers = query["exchange_producers"]
                if len(consumers) != args.exchange_consumers or {row[1] for row in producers} != set(ids):
                    raise RuntimeError(f"Expected {args.exchange_consumers} exchange consumers and both producers: {query}")
            print(f"{query['query_id']}: {len(tasks)} native tasks, {len(query['rows'])} rows")


if __name__ == "__main__":
    main()
