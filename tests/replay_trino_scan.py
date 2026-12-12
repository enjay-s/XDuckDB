"""回放由本机原版 Trino 484 生成的单列 Iceberg 扫描任务。"""

import argparse
import json
from pathlib import Path

from local_worker_http import RESULT, TASK, fetch, require, rows_in_response, running_worker


def replay(executable, warehouse, requests):
    """在独立 Worker 进程中按序提交捕获的 TaskUpdate，分页读取并 ACK 结果，最后核对 Task 终态并返回解码行。"""
    first = requests[0]
    root = first["fragment"]["root"]
    scan = root["source"] if root["@type"] == "output" else root
    catalog = scan["table"]["catalogHandle"]
    rows = []
    with running_worker(executable, catalog, warehouse) as (port, _):
        for document in requests:
            code, _, response = fetch(port, "POST", TASK, document)
            require(code == 200, f"Native TaskUpdate returned {code}: {response.decode('utf-8', 'replace')}")
        token = 0
        for _ in range(1000):
            code, headers, payload = fetch(port, "GET", RESULT + str(token))
            require(code in (200, 204), f"Native result returned {code}")
            require(headers["x-trino-task-failed"] == "false", "Native scan failed")
            if code == 200:
                rows.extend(rows_in_response(payload))
                token = int(headers["x-trino-page-end-sequence-id"])
                require(fetch(port, "GET", RESULT + str(token) + "/acknowledge")[0] == 200, "Native result ack failed")
            if headers["x-trino-buffer-complete"] == "true":
                break
        else:
            raise RuntimeError("Native scan did not finish")
        require(fetch(port, "DELETE", RESULT[:-1])[0] == 204, "Native result close failed")
        code, _, status = fetch(port, "GET", TASK + "/status")
        require(code == 200 and json.loads(status)["state"] == "FINISHED", "Wrong Native task terminal state")
    return rows


def main():
    """解析 Worker、warehouse 和捕获请求路径，按序重放 TaskUpdate 并核对分页结果与终态。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker", required=True)
    parser.add_argument("--warehouse", type=Path, required=True)
    parser.add_argument("--requests", type=Path, required=True)
    parser.add_argument("--query-id", required=True)
    parser.add_argument("--expected", required=True, help="Java 返回的单列行集，使用 JSON 数组")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    tasks = {}
    with args.requests.open() as source:
        for line in source:
            event = json.loads(line)
            task_id = event["path"].split("/")[-1]
            if task_id.startswith(args.query_id + "."):
                tasks.setdefault(task_id, []).append(event["request"])
    require(len(tasks) >= 2, "Expected at least two captured Trino scan tasks")
    results = {}
    for task_id, requests in tasks.items():
        require(requests[0].get("fragment"), "Task replay needs the first Fragment")
        results[task_id] = replay(args.worker, args.warehouse, requests)
    actual = [row for rows in results.values() for row in rows]
    expected = json.loads(args.expected)
    sort_key = lambda value: (value is not None, value)
    with args.output.open("x") as output:
        json.dump({"query_id": args.query_id, "expected": expected, "actual": actual, "tasks": results}, output, indent=2)
        output.write("\n")
    require(sorted(actual, key=sort_key) == sorted(expected, key=sort_key), "Native replay differs from Trino result")
    print(f"{args.query_id}: {len(tasks)} native processes and {len(actual)} rows match Trino")


if __name__ == "__main__":
    main()
