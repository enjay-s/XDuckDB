#!/usr/bin/env python3
"""验证 Trino 生产者在未确认 token gap 中失败时保留权威资源错误。

测试使用本机 DuckWorker 生成真实的两列 PARTIAL aggregation Page，再由回环
HTTP peer 回放 R27 CI 中出现的失败水位。它不启动 Java/Trino，因此覆盖的是
DuckWorker Direct Exchange 客户端与 Task 错误分类合同。
"""

import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import local_worker_http as contract


CATALOG = "lake:normal:fixture"
PRODUCER = "upstream.1.0.0"
OUTPUT = f"/v1/task/{PRODUCER}/results/0"
STATUS = f"/v1/task/{PRODUCER}/status"


def require(condition, message):
    """断言测试条件成立；失败时抛出带上下文的 RuntimeError。"""
    if not condition:
        raise RuntimeError(message)


@contextmanager
def worker(executable, directory, env):
    """启动 token-gap Consumer Worker 并读取绑定端口，退出时先 SIGTERM，超过 5 秒再 SIGKILL，避免测试进程残留。"""
    process = subprocess.Popen(
        [executable, "0", CATALOG, str(directory), "1", "native-token-gap", "fixture"],
        stdout=subprocess.PIPE,
        env=env,
        universal_newlines=True,
    )
    try:
        require(contract.select.select([process.stdout], [], [], 10)[0], "DuckWorker did not bind")
        port = int(process.stdout.readline())
        yield port
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


def partial_count_page_document(directory):
    """构造与 final_count_update 的 [id, partial_count] 布局一致的 PARTIAL Task。"""
    document = contract.request(directory / "broadcast-http-fixture.parquet")
    fragment = document["fragment"]
    scheme = fragment["outputPartitioningScheme"]
    key = scheme["outputLayout"][0]
    partial_count = {"name": "partial_count", "type": "bigint"}

    scheme["outputLayout"] = [key, partial_count]
    scheme["partitioning"]["handle"]["connectorHandle"].update(
        partitioning="FIXED", function="HASH"
    )
    scheme["partitioning"]["arguments"] = [
        {"expression": {"@type": "reference", **key}}
    ]
    scheme["bucketToPartition"] = [0]

    root = fragment["root"]
    root["table"]["connectorHandle"].update(
        specId=0, partitionSpecJsons={"0": '{"spec-id":0,"fields":[]}'}
    )
    document["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["specId"] = 0

    fragment["root"] = {
        "@type": "aggregation",
        "id": "18",
        "step": "PARTIAL",
        "aggregations": {
            "6|bigint|partial_count": {
                "resolvedFunction": {
                    "signature": {
                        "name": {
                            "catalogName": "system",
                            "schemaName": "builtin",
                            "functionName": "count",
                        },
                        "argumentTypes": [],
                        "returnType": "bigint",
                    },
                    "catalogHandle": "system:normal:system",
                    "functionId": "count():bigint",
                    "functionKind": "AGGREGATE",
                },
                "arguments": [],
                "distinct": False,
            }
        },
        "preGroupedSymbols": [],
        "groupingSets": {
            "groupingKeys": [key],
            "groupingSetCount": 1,
            "globalGroupingSets": [],
        },
        "source": root,
    }
    return document


def wait_failed_task(port, headers, task):
    """轮询 Consumer Task status 直到 FAILED 或 10 秒超时，返回完整状态供错误码和内存释放断言。"""
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        code, _, body = contract.fetch(port, "GET", task + "/status", headers=headers)
        require(code == 200, f"consumer status unavailable: {code}")
        status = json.loads(body)
        if status["state"] == "FAILED":
            return status
        time.sleep(0.01)
    raise RuntimeError("token-gap consumer did not reach FAILED")


def main():
    """解析 Worker 和 fixture 参数，启动回环 Peer 复现 token gap，并核对权威错误、重试和资源释放。"""
    require(len(sys.argv) >= 3, "usage: remote_source_token_gap_test.py WORKER ICEBERG_TEST")
    executable = sys.argv[1]
    iceberg_test = sys.argv[2]
    # fixture 子进程会把 cwd 切到临时目录；相对路径必须在切换前转成绝对路径，
    # 否则 Python 能启动脚本，却会在执行二进制时得到 ENOENT。
    executable = str(Path(executable).resolve())
    iceberg_test = str(Path(iceberg_test).resolve())

    with tempfile.TemporaryDirectory(prefix="token-gap-", dir=os.getcwd()) as name:
        directory = Path(name)
        fixture = subprocess.run(
            [iceberg_test, "--make-fixture"],
            cwd=directory,
            check=True,
            timeout=30,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        require(fixture.returncode == 0, "fixture generation failed")

        headers, base_env = contract.fixture_auth()
        env = dict(
            base_env,
            XDUCKDB_FINAL_AGGREGATION="true",
            XDUCKDB_SHUTDOWN_GRACE_SECONDS="1",
        )

        requests = []
        fixture_page = b""
        state = {"serve_gap": False}

        class Peer(BaseHTTPRequestHandler):
            """可控 RemoteSource Peer，按 gap 状态返回 Page、空响应或等待，用于复现 token 缺口。"""
            def do_GET(self):
                """处理 HTTP GET 请求，按当前测试场景返回固定响应、代理上游或模拟等待。"""
                requests.append(self.path)

                if self.path == OUTPUT + "/0":
                    if state["serve_gap"]:
                        self.send_response(200)
                        self.send_header("Content-Type", "application/x-trino-pages")
                        self.send_header("X-Trino-Task-Instance-Id", "19")
                        self.send_header("X-Trino-Page-Sequence-Id", "0")
                        self.send_header("X-Trino-Page-End-Sequence-Id", "1")
                        self.send_header("X-Trino-Buffer-Complete", "false")
                        self.send_header("X-Trino-Task-Failed", "false")
                        self.end_headers()
                        self.wfile.write(fixture_page)
                        return

                    self.send_response(204)
                    self.send_header("X-Trino-Task-Instance-Id", "19")
                    self.send_header("X-Trino-Page-Sequence-Id", "0")
                    self.send_header("X-Trino-Page-End-Sequence-Id", "0")
                    self.send_header("X-Trino-Buffer-Complete", "false")
                    self.send_header("X-Trino-Task-Failed", "true")
                    self.end_headers()
                    return

                if self.path == OUTPUT + "/1":
                    self.send_response(204)
                    self.send_header("X-Trino-Task-Instance-Id", "19")
                    # 隐式 ACK token=1 尚未到达生产者，失败释放后的水位仍停在 0。
                    self.send_header("X-Trino-Page-Sequence-Id", "0")
                    self.send_header("X-Trino-Page-End-Sequence-Id", "0")
                    self.send_header("X-Trino-Buffer-Complete", "true")
                    self.send_header("X-Trino-Task-Failed", "true")
                    self.end_headers()
                    return

                if self.path == STATUS:
                    payload = {
                        "taskId": PRODUCER,
                        "taskInstanceId": 19,
                        "state": "FAILED",
                        "failures": [
                            {
                                "message": "retained Exchange pages exceeded the local memory limit",
                                "errorCode": {
                                    "name": "EXCEEDED_LOCAL_MEMORY_LIMIT",
                                    "code": 131079,
                                    "type": "INSUFFICIENT_RESOURCES",
                                },
                            }
                        ],
                    }
                    body = json.dumps(payload).encode()
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return

                self.send_error(404)

            def log_message(self, *args):
                """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
                pass

        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer, worker(
            executable, directory, env
        ) as port:
            thread = threading.Thread(target=peer.serve_forever, daemon=True)
            thread.start()
            try:
                # 先让同一个 DuckWorker 生成两列真实 Page，确保 peer 回放的字节可被
                # final_count_update 的 RemoteSource 解码为 [id, partial_count]。
                page_document = partial_count_page_document(directory)
                page_task = "/v1/task/pagefixture.0.0.0"
                code, _, body = contract.fetch(
                    port, "POST", page_task, page_document, headers=headers
                )
                require(code == 200, f"PAGE PARTIAL Task was rejected: {body!r}")

                deadline = time.monotonic() + 10
                while not fixture_page and time.monotonic() < deadline:
                    code, page_headers, body = contract.fetch(
                        port, "GET", page_task + "/results/0/0", headers=headers
                    )
                    if code == 200:
                        fixture_page = body
                        require(
                            page_headers["x-trino-page-end-sequence-id"] == "1",
                            "PARTIAL fixture must publish one advancing page",
                        )
                    elif code == 204:
                        time.sleep(0.01)
                    else:
                        raise RuntimeError(f"fixture page GET failed: {code}")

                require(fixture_page, "PARTIAL fixture did not produce a page")
                contract.fetch(port, "DELETE", page_task, headers=headers)

                state["serve_gap"] = True
                requests.clear()

                update = contract.final_count_update(
                    contract.request(directory / "broadcast-http-fixture.parquet"),
                    PRODUCER,
                    f"http://127.0.0.1:{peer.server_port}{OUTPUT}",
                )
                task = "/v1/task/upstream.0.0.0"
                code, _, body = contract.fetch(port, "POST", task, update, headers=headers)
                require(code == 200, f"token-gap consumer was rejected: {body!r}")

                status = wait_failed_task(port, headers, task)
                failure, = status["failures"]
                error = failure.get("errorCode", {})
                require(
                    error.get("name") == "EXCEEDED_LOCAL_MEMORY_LIMIT"
                    and error.get("code") == 131079
                    and error.get("type") == "INSUFFICIENT_RESOURCES",
                    f"token-gap masked the upstream resource error: {error}",
                )
                require(
                    requests == [OUTPUT + "/0", OUTPUT + "/1", STATUS],
                    f"unexpected upstream request sequence: {requests}",
                )
                require(status["memoryReservation"] == "0B", "failed consumer retained memory")
                contract.fetch(port, "DELETE", task, headers=headers)
                print("Exchange failure across unacknowledged token gap: PASS")
            finally:
                peer.shutdown()
                thread.join(timeout=5)


if __name__ == "__main__":
    main()
