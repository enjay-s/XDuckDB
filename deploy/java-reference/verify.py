"""生成公开 Iceberg 样本，并记录原版 Trino 对照查询的实际任务落点。"""

import argparse
import json
import os
import ssl
import time
from pathlib import Path
from urllib import request


def fetch(url, sql=None, session=None, *, timeout_seconds=15):
    """发起一次 HTTP GET 请求，返回状态码、响应头和响应体。"""
    request_headers = {"X-Trino-User": "xduckdb-fixture", "X-Trino-Source": "xduckdb-java-reference"}
    if session is not None:
        request_headers["X-Trino-Session"] = session
    body = sql.encode() if sql is not None else None
    ca = os.environ.get("XDUCKDB_FIXTURE_CA")
    context = ssl.create_default_context(cafile=ca) if ca and url.startswith("https://") else None
    with request.urlopen(request.Request(url, body, headers=request_headers), timeout=timeout_seconds,
                         context=context) as response:
        return json.load(response)


def execute(endpoint, sql, session=None, *, timeout_seconds=180):
    """提交 SQL 并跟随 Trino nextUri 分页汇总数据行；查询错误或超过截止时间时抛出包含 QueryId 的异常。"""
    page = fetch(endpoint + "/v1/statement", sql, session)
    query_id = page["id"]
    rows = []
    deadline = time.monotonic() + timeout_seconds
    while True:
        if "error" in page:
            raise RuntimeError(f"{query_id}: {page['error']['message']}")
        rows.extend(page.get("data", []))
        if not page.get("nextUri"):
            return query_id, rows
        if time.monotonic() >= deadline:
            raise TimeoutError(f"{query_id}: query did not finish")
        page = fetch(page["nextUri"])


def ready(endpoint):
    """轮询 Coordinator info 和 active Worker 数量，要求恰好两个非 coordinator active 节点；60 次尝试后仍不满足则失败。"""
    for attempt in range(60):
        try:
            if not fetch(endpoint + "/v1/info")["starting"]:
                _, nodes = execute(endpoint, "SELECT count(*) FROM system.runtime.nodes WHERE NOT coordinator AND state = 'active'")
                if nodes == [[2]]:
                    return
        except OSError:
            pass
        time.sleep(2)
    raise RuntimeError("Both Java Workers must be active")


def main():
    """解析 Coordinator 地址、SQL 和会话参数，执行查询并输出或保存脱敏的结果与 QueryInfo。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endpoint", default="http://127.0.0.1:18080")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("Choose an unused output file")
    endpoint = args.endpoint.rstrip("/")
    ready(endpoint)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    schema = "fixture_" + str(time.time_ns())
    table = f"lake.{schema}.orders"
    execute(endpoint, f"CREATE SCHEMA lake.{schema}")
    execute(endpoint, f"CREATE TABLE {table} (id BIGINT, region VARCHAR, amount BIGINT, label VARCHAR) WITH (format_version=2)")
    execute(endpoint, f"INSERT INTO {table} VALUES (1, 'east', 10, '上海'), (2, 'east', NULL, ''), (3, 'east', 7, NULL)")
    execute(endpoint, f"INSERT INTO {table} VALUES (4, 'west', 5, 'café 🌏'), (5, 'west', 5, 'plain')")

    query = f"SELECT region, count(*), sum(amount) FROM {table} GROUP BY 1 ORDER BY 1"
    query_id, actual = execute(endpoint, query)
    expected = [["east", 3, 17], ["west", 2, 10]]
    _, tasks = execute(endpoint,
        "SELECT stage_id, task_id, node_id FROM system.runtime.tasks "
        f"WHERE query_id = '{query_id}' ORDER BY stage_id, task_id")
    _, snapshots = execute(endpoint,
        f'SELECT snapshot_id FROM lake.{schema}."orders$snapshots" ORDER BY committed_at')
    _, files = execute(endpoint, f'SELECT count(*) FROM lake.{schema}."orders$files"')
    report = {
        "trino": "484",
        "table": table,
        "query_id": query_id,
        "query": query,
        "expected": expected,
        "actual": actual,
        "tasks": tasks,
        "snapshots": snapshots,
        "files": files,
    }
    with args.output.open("x") as output:
        json.dump(report, output, indent=2)
        output.write("\n")
    if actual != expected or files[0][0] < 2 or not tasks:
        raise SystemExit("Incorrect results, insufficient data files, or missing Task evidence")
    if len({row[2] for row in tasks}) != 2:
        raise SystemExit("The observed query did not execute on both workers")


if __name__ == "__main__":
    main()
