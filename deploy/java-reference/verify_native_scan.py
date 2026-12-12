"""由原版 484 Coordinator 调度两台回环 Native Worker 并消费结果。"""

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hmac
import json
import os
from pathlib import Path
import select
import subprocess
import time
from urllib.error import HTTPError

from verify import execute, fetch


def worker_task_token():
    """为当前测试拓扑生成短期 TaskInfo 读回凭据。"""
    secret = os.environ["XDUCKDB_TRINO_SHARED_SECRET"].encode()
    key = hmac.digest(hmac.digest(bytes(32), secret, "sha256"), b"internal-communication\x01", "sha256")

    def encode(value):
        """执行 URL-safe Base64 编码并去除填充，供 JWT header 和 payload 使用。"""
        return base64.urlsafe_b64encode(value).rstrip(b"=")

    payload = json.dumps({"sub": "xduckdb-fixture", "exp": int(time.time()) + 60}).encode()
    message = encode(b'{"alg":"HS256"}') + b"." + encode(payload)
    return (message + b"." + encode(hmac.digest(key, message, "sha256"))).decode()


def start_worker(stack, args, node_id, host="127.0.0.1", listen_port=0, peers="", netns_pid=None,
                 *, expected_exits=None, log_path=None):
    """启动 Worker 并在退出 stack 时收尾。故障注入可按进程登记已确认的退出码。"""
    env = dict(os.environ, XDUCKDB_WORKER_HOST=host, XDUCKDB_EXCHANGE_PEERS=peers)
    env.update(getattr(args, "worker_environment", {}))
    # 短生命周期的测试拓扑在查询验证结束后才停止，无需跨两个节点轮询周期。
    env.setdefault("XDUCKDB_SHUTDOWN_GRACE_SECONDS", "1")
    # Worker 还需最多 10 秒清理资源。额外 5 秒覆盖节点注册请求和信号观察间隔。
    stop_timeout = 15
    for key, default in (("XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS", "30"), ("XDUCKDB_SHUTDOWN_GRACE_SECONDS", "12")):
        value = (env.get(key) or default).lstrip("0")
        if not (value.isascii() and value.isdecimal() and len(value) <= 4 and 1 <= int(value) <= 3600):
            raise ValueError(f"{key} must be an integer in [1, 3600]")
        stop_timeout += int(value)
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
    log_file = log_path.open("wb") if log_path is not None else None
    worker = subprocess.Popen(
        command,
        stdout=log_file if log_file is not None else subprocess.PIPE,
        stderr=subprocess.STDOUT if log_file is not None else subprocess.PIPE,
        text=log_file is None,
        env=env,
    )

    def stop(exc_type, _exc, _traceback):
        """停止外部进程，优先优雅退出，超时后按合同强制终止。"""
        try:
            if worker.poll() is None:
                worker.terminate()
                try:
                    worker.wait(timeout=stop_timeout)
                except subprocess.TimeoutExpired as error:
                    worker.kill()
                    worker.wait()
                    raise TimeoutError(f"{node_id} exceeded its shutdown allowance of {stop_timeout}s") from error
            expected = expected_exits.get(worker.pid, 0) if expected_exits is not None else 0
            # 查询或启动已经失败时保留原始异常。
            if exc_type is None and worker.returncode != expected:
                raise RuntimeError(f"{node_id} exited with status {worker.returncode}; expected {expected}")
        finally:
            if log_file is not None:
                log_file.close()
            elif worker.stdout is not None:
                worker.stdout.close()

    stack.push(stop)
    if log_file is not None:
        if listen_port:
            # TLS 夹具中的 Worker 只监听 HTTPS；就绪探测必须使用同一协议和 CA，
            # 否则明文请求会在 TLS 端口上失败并把已启动的 Worker 误判为未绑定。
            scheme = "https" if getattr(args, "tls_fixture", None) else "http"
            info_url = f"{scheme}://{host}:{listen_port}/v1/info"
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                if worker.poll() is not None:
                    raise RuntimeError(f"{node_id} exited early; see {log_path}")
                try:
                    fetch(info_url, timeout_seconds=2)
                    return worker, listen_port
                except OSError:
                    time.sleep(0.1)
            raise TimeoutError(f"{node_id} did not bind; see {log_path}")

        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if log_path.exists() and log_path.read_text().strip():
                return worker, int(log_path.read_text().splitlines()[0].strip())
            if worker.poll() is not None:
                raise RuntimeError(f"{node_id} exited early; see {log_path}")
            time.sleep(0.05)
        raise TimeoutError(f"{node_id} did not print port; see {log_path}")

    if not select.select([worker.stdout], [], [], 10)[0]:
        raise TimeoutError(f"{node_id} did not bind")
    return worker, int(worker.stdout.readline())


def run_query(endpoint, sql, session=None):
    """执行 SQL 后回读 QueryInfo，提取结果行、Stage/Task 路由、Task 端点和 Exchange 边，供结果与计划合同断言。"""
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
    """分页等待预期失败并返回精确 errorName 和 QueryId；查询成功、错误名不匹配或超时均判失败。"""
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
    """解析 Worker、Coordinator 和预期错误参数，执行 Native 扫描或失败分类验证并核对精确 Trino errorName。"""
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
