"""由原版 484 Coordinator 调度两台回环 Native Worker 并消费结果。"""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import select
import subprocess
import time
from urllib.error import HTTPError

from verify import execute, fetch


def start_worker(stack, args, node_id):
    worker = subprocess.Popen(
        [args.worker, "0", args.catalog_id, str(args.warehouse), str(args.coordinator_port),
         node_id, args.environment],
        stdout=subprocess.PIPE, text=True,
    )

    def stop():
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
    return int(worker.stdout.readline())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", required=True)
    parser.add_argument("--warehouse", type=Path, required=True)
    parser.add_argument("--coordinator-port", type=int, required=True)
    parser.add_argument("--catalog-id", default="lake:normal:default")
    parser.add_argument("--environment", required=True)
    parser.add_argument("--sql", required=True)
    parser.add_argument("--expected", required=True, help="Java 基线行集的 JSON 数组")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not os.environ.get("XDUCKDB_TRINO_SHARED_SECRET"):
        parser.error("Set XDUCKDB_TRINO_SHARED_SECRET from the local fixture configuration")
    if args.output.exists():
        parser.error("Choose an unused output file")
    endpoint = f"http://127.0.0.1:{args.coordinator_port}"
    with ExitStack() as stack:
        ids = ["native-a", "native-b"]
        ports = [start_worker(stack, args, node) for node in ids]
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
        query_id, actual = execute(endpoint, args.sql)
        query = fetch(endpoint + "/v1/query/" + query_id)
        if query["state"] != "FINISHED":
            raise RuntimeError(f"{query_id}: expected FINISHED, got {query['state']}")
        tasks = []
        for stage in query["stages"]["stages"]:
            for item in stage["tasks"]:
                status = item["taskStatus"]
                tasks.append([stage["stageId"], status["taskId"], status["nodeId"], status["state"]])
        tasks.sort()
        expected = json.loads(args.expected)
        result = {"query_id": query_id, "sql": args.sql, "expected": expected, "actual": actual,
                  "tasks": tasks, "unauthenticated_status": denied}
        with args.output.open("x") as output:
            json.dump(result, output, indent=2)
            output.write("\n")
        if sorted(actual, key=repr) != sorted(expected, key=repr):
            raise RuntimeError("Native result differs from the Java baseline")
        if {row[2] for row in tasks} != set(ids) or any(row[3] != "FINISHED" for row in tasks):
            raise RuntimeError(f"Expected finished tasks on both Native Workers: {tasks}")
        print(f"{query_id}: {len(tasks)} native tasks, {len(actual)} rows")


if __name__ == "__main__":
    main()
