"""通过回环 HTTP 验证客户端如何读取、确认和关闭本地 Iceberg Task。"""

import copy
import base64
from concurrent.futures import ThreadPoolExecutor, TimeoutError as FutureTimeout, wait
from contextlib import contextmanager
import hmac
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import tempfile
import threading
import time


TASK = "/v1/task/local"
RESULT = TASK + "/results/0/"
ROWS = 1_000_000
CATALOG = "lake:normal:fixture"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def fetch(port, method, path, payload=None, headers=None):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        body = None if payload is None else json.dumps(payload)
        connection.request(method, path, body=body, headers={
            "Content-Type": "application/json",
            "X-Trino-Max-Size": "32kB",
            **(headers or {}),
        })
        response = connection.getresponse()
        return response.status, {k.lower(): v for k, v in response.getheaders()}, response.read()
    finally:
        connection.close()


def request(file):
    symbol = {"name": "id", "type": "bigint"}
    fragment = {
        "partitionedSources": ["17"],
        "languageFunctions": {},
        "outputPartitioningScheme": {
            "partitioning": {
                "handle": {"scaleWriters": False, "connectorHandle": {
                    "partitioning": "SINGLE", "function": "SINGLE"
                }},
                "arguments": [],
            },
            "outputLayout": [symbol],
            "replicateNullsAndAny": False,
        },
        "root": {
            "@type": "tableScan",
            "id": "17",
            "updateTarget": False,
            "outputSymbols": [symbol],
            "table": {"catalogHandle": CATALOG, "connectorHandle": {
                "tableType": "DATA",
                "formatVersion": 2,
                "enforcedPredicate": {"columnDomains": []},
                "unenforcedPredicate": {"columnDomains": []},
                "storageProperties": {},
            }},
            "assignments": {"6|bigint|id": {
                "type": "bigint", "baseType": "bigint", "path": [],
                "baseColumnIdentity": {"id": 17, "typeCategory": "PRIMITIVE"},
            }},
        },
    }
    size = file.stat().st_size
    return {
        "fragment": fragment,
        "extraCredentials": {},
        "tableCredentials": {},
        "dynamicFilterDomains": {},
        "speculative": False,
        "outputIds": {
            "@type": "pipelined", "type": "PARTITIONED", "version": 1,
            "buffers": {"0": 0}, "noMoreBufferIds": True,
        },
        "splitAssignments": [{
            "planNodeId": "17", "noMoreSplits": True, "splits": [{
                "sequenceId": 1, "planNodeId": "17", "split": {
                    "catalogHandle": CATALOG,
                    "connectorSplit": {
                        "fileFormat": "PARQUET", "path": str(file), "start": 0,
                        "fileSize": size, "length": size, "partitionValues": [], "deletes": [],
                    },
                },
            }],
        }],
    }


def rows_in_response(body):
    magic, _, count = struct.unpack_from("<IQI", body)
    require(magic == 0xFEA4F001 and count > 0, "Unexpected Trino response envelope")
    pos = 16
    for _ in range(count):
        rows, raw_size, actual_size = struct.unpack_from("<III", body, pos)
        require(raw_size == actual_size, "Fixture requested uncompressed pages")
        pos += 12
        end = pos + actual_size
        channels, name_size = struct.unpack_from("<II", body, pos)
        pos += 8
        require(channels == 1 and body[pos:pos + name_size] == b"LONG_ARRAY", "Unexpected Trino block")
        pos += name_size
        block_rows, has_nulls = struct.unpack_from("<IB", body, pos)
        pos += 5
        require(block_rows == rows, "Block row count differs from its page")
        words = []
        if has_nulls:
            word_count = (rows + 63) // 64
            words = struct.unpack_from("<" + "Q" * word_count, body, pos)
            pos += word_count * 8 + 4
        for row in range(rows):
            if words and not (words[row // 64] & (1 << (row % 64))):
                yield None
            else:
                yield struct.unpack_from("<q", body, pos)[0]
                pos += 8
        require(pos == end, "Page framing left unexpected bytes")
    require(pos == len(body), "Result response left unexpected bytes")


def check(port, file):
    update = request(file)
    unsupported = copy.deepcopy(update)
    unsupported["outputIds"]["buffers"]["1"] = 1
    require(fetch(port, "POST", TASK, unsupported)[0] == 400, "Multiple output partitions must be rejected")
    update["tableCredentials"] = {"17": {
        "@type": "iceberg:io.trino.plugin.iceberg.IcebergTableCredentials",
        "fileIoProperties": {}, "storageCredentials": [],
    }}
    unsupported = copy.deepcopy(update)
    unsupported["tableCredentials"]["17"]["storageCredentials"] = [{"prefix": "s3://fixture/", "config": {}}]
    require(fetch(port, "POST", TASK, unsupported)[0] == 400, "Vended credentials must be rejected")
    expected = 0
    nulls = 0
    seen = bytearray(ROWS)
    code, _, _ = fetch(port, "POST", TASK, update)
    require(code == 200, "Task POST failed")
    code, headers, body = fetch(port, "GET", RESULT + "0")
    instance_id = headers.get("x-trino-task-instance-id", "0")
    require(code == 200 and int(instance_id) > 0, "Missing initial result identity")
    require(fetch(port, "GET", RESULT + "0")[2] == body, "A replayed token changed its result")
    require(fetch(port, "POST", TASK, update)[0] == 200, "Task retry must be idempotent")
    token = 0
    for _ in range(ROWS // 1024 + 128):
        code, headers, body = fetch(port, "GET", RESULT + str(token))
        next_token = int(headers["x-trino-page-end-sequence-id"])
        require(int(headers["x-trino-page-sequence-id"]) == token, "Incorrect response token")
        require(headers["x-trino-task-instance-id"] == instance_id, "Task instance changed during replay")
        require(headers["x-trino-task-failed"] == "false", "The scan task failed")
        if code == 204:
            require(token == next_token, "An empty response advanced the token")
            if headers["x-trino-buffer-complete"] == "true":
                break
            continue
        require(code == 200 and next_token > token, "Unexpected Trino result response")
        for row in rows_in_response(body):
            expected += 1
            if row is None:
                nulls += 1
            else:
                require(0 <= row < ROWS and row != 1 and not seen[row], "Wrong or duplicate result row")
                seen[row] = 1
        token = next_token
        require(fetch(port, "GET", RESULT + str(token) + "/acknowledge")[0] == 200, "Page ACK failed")
    else:
        raise RuntimeError("Worker never completed result production")
    require(expected == ROWS and nulls == 1, "HTTP result lost rows or NULL values")
    require(fetch(port, "DELETE", RESULT[:-1])[0] == 204, "Output close failed")
    status = fetch(port, "GET", TASK + "/status")
    require(status[0] == 200 and json.loads(status[2])["state"] == "FINISHED", "Task did not finish")
    code, terminal_headers, _ = fetch(port, "GET", RESULT + str(token))
    require(code == 204 and terminal_headers["x-trino-buffer-complete"] == "true" and
            terminal_headers["x-trino-page-end-sequence-id"] == str(token) and
            terminal_headers["x-trino-task-instance-id"] == instance_id, "Closed output lost its final token")
    code, stale_headers, _ = fetch(port, "GET", RESULT + "0")
    require(code == 204 and stale_headers["x-trino-buffer-complete"] == "false" and
            stale_headers["x-trino-page-end-sequence-id"] == "0", "Closed output changed stale token behavior")
    print("Loopback Task POST, replay, result GET, acknowledge, output close and typed rows: PASS")


@contextmanager
def running_worker(executable, catalog, directory, extra=(), env=None):
    with subprocess.Popen([executable, "0", catalog, str(directory), *extra], stdout=subprocess.PIPE, env=env,
                          universal_newlines=True) as worker:
        try:
            require(select.select([worker.stdout], [], [], 10)[0], "Worker did not bind")
            yield int(worker.stdout.readline()), worker
        finally:
            if worker.poll() is None:
                worker.terminate()
                try:
                    worker.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    worker.kill()


def check_exchange_retry(call, document):
    # 对同一个结果 token 注入暂时不可用，然后返回空输入的 EOS。
    statuses = [408, 429, 502, 503, 504, 204]
    requests = []
    requested_sizes = []
    producer = "retry.1.0.0"
    output = f"/v1/task/{producer}/results/0"
    unavailable_output = "/v1/task/retry.1.1.0/results/0"
    waiting = threading.Event()
    release = threading.Event()
    sent = threading.Event()
    healthy_producer = False
    healthy_reply = threading.Event()
    finish_producer = threading.Event()
    occupy_exchange = False
    started_exchange = threading.Barrier(3)
    release_exchange = threading.Event()

    class Peer(BaseHTTPRequestHandler):
        def send_empty(self, complete):
            self.send_response(204)
            self.send_header("X-Trino-Task-Instance-Id", "17")
            self.send_header("X-Trino-Page-Sequence-Id", "0")
            self.send_header("X-Trino-Page-End-Sequence-Id", "0")
            self.send_header("X-Trino-Buffer-Complete", "true" if complete else "false")
            self.send_header("X-Trino-Task-Failed", "false")
            self.end_headers()

        def do_GET(self):
            requested_sizes.append(self.headers.get("X-Trino-Max-Size"))
            if self.path == unavailable_output + "/0":
                self.send_response(503)
                self.end_headers()
                return
            index = len(requests)
            requests.append(("GET", self.path))
            if occupy_exchange:
                started_exchange.wait(3)
                release_exchange.wait(3)
                self.send_empty(False)
                return
            if healthy_producer:
                self.send_empty(finish_producer.is_set())
                healthy_reply.set()
                return
            if statuses == [200]:
                waiting.set()
                release.wait(3)
                self.send_empty(False)
                sent.set()
                return
            status = statuses[index] if index < len(statuses) else 400
            if status == 204:
                self.send_empty(True)
            else:
                self.send_response(status)
                self.end_headers()

        def do_DELETE(self):
            requests.append(("DELETE", self.path))
            self.send_response(204)
            self.end_headers()

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        thread = threading.Thread(target=peer.serve_forever)
        thread.start()
        try:
            update = copy.deepcopy(document)
            fragment = update["fragment"]
            key = fragment["outputPartitioningScheme"]["outputLayout"][0]
            partial_count = {"name": "partial_count", "type": "bigint"}
            fragment["partitionedSources"] = []
            fragment["root"] = {
                "@type": "aggregation", "step": "FINAL", "preGroupedSymbols": [],
                "aggregations": {"6|bigint|count": {
                    "resolvedFunction": {
                        "signature": {"name": {"catalogName": "system", "schemaName": "builtin", "functionName": "count"},
                                      "argumentTypes": [], "returnType": "bigint"},
                        "catalogHandle": "system:normal:system", "functionId": "count():bigint",
                        "functionKind": "AGGREGATE",
                    },
                    "arguments": [{"@type": "reference", **partial_count}], "distinct": False,
                }},
                "groupingSets": {"groupingKeys": [key], "groupingSetCount": 1, "globalGroupingSets": []},
                "source": {"@type": "remoteSource", "id": "17", "sourceFragmentIds": ["1"],
                           "outputs": [key, partial_count], "retryPolicy": "NONE", "exchangeType": "REPARTITION"},
            }
            split = update["splitAssignments"][0]["splits"][0]
            split["split"] = {"catalogHandle": "$remote:normal:remote", "connectorSplit": {
                "@type": "system:io.trino.split.RemoteSplit", "exchangeInput": {
                    "@type": "direct", "taskId": producer, "location": f"http://127.0.0.1:{peer.server_port}{output}"}}}
            for attempt, expected_failed in enumerate((False, True)):
                if expected_failed:
                    statuses[:] = [404]
                    requests.clear()
                task = f"/v1/task/retry.0.0.{attempt}"
                require(call("POST", task, update)[0] == 200, "Remote Task was rejected")
                for _ in range(50):
                    code, headers, _ = call("GET", task + "/results/0/0")
                    require(code == 204, "Empty input must produce an empty result")
                    failed = headers["x-trino-task-failed"] == "true"
                    if failed or headers["x-trino-buffer-complete"] == "true":
                        break
                else:
                    raise RuntimeError("Remote Task did not finish the read")
                require(failed == expected_failed, f"Unexpected Task failure={failed} after {requests}")
                expected = [("GET", output + "/0")] * len(statuses)
                if not expected_failed:
                    expected.append(("DELETE", output))
                require(requests == expected, f"Unexpected exchange requests: {requests}")
                require(set(requested_sizes) == {"262144B"},
                        f"Exchange GET did not use the configured byte budget: {requested_sizes}")
                require(call("DELETE", task + "/results/0")[0] == 204, "Consumer cleanup failed")
                code, headers, _ = call("GET", task)
                require(code == 200 and (headers["x-xduckdb-final-aggregation"] == "true") != expected_failed,
                        "Only the successful RemoteSource Task must complete the FINAL pipeline")

            statuses[:] = [200]
            requests.clear()
            task = "/v1/task/retry.0.0.2"
            require(call("POST", task, update)[0] == 200, "Delayed Remote Task was rejected")
            require(waiting.wait(2), "The Task did not issue its Exchange GET")
            with ThreadPoolExecutor(max_workers=1) as client:
                try:
                    pending = client.submit(call, "DELETE", task)
                    code, _, body = pending.result(timeout=0.75)
                    require(code == 200 and json.loads(body)["taskStatus"]["state"] == "CANCELED",
                            "Cancellation must finish while an upstream GET is blocked")
                finally:
                    release.set()
            require(sent.wait(2), "The peer did not release its delayed response")
            for _ in range(5):
                require(json.loads(call("GET", task + "/status")[2])["state"] == "CANCELED",
                        "A late Exchange response reopened a canceled Task")
                time.sleep(0.02)
            require(requests == [("GET", output + "/0")], "Cancellation scheduled an extra Exchange request")

            # 模拟阻塞算子在超过传输重试窗口后才产生结果，期间每次 GET 正常应答。
            requests.clear()
            healthy_producer = True
            task = "/v1/task/retry.0.0.3"
            require(call("POST", task, update)[0] == 200, "Slow healthy Remote Task was rejected")
            require(healthy_reply.wait(2), "Slow healthy producer did not receive a GET")
            unavailable = copy.deepcopy(update)
            remote = unavailable["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["exchangeInput"]
            remote.update(taskId="retry.1.1.0", location=f"http://127.0.0.1:{peer.server_port}{unavailable_output}")
            failed_task = "/v1/task/retry.0.0.6"
            require(call("POST", failed_task, unavailable)[0] == 200, "Unavailable producer Task was rejected")
            time.sleep(31)
            state = json.loads(call("GET", task + "/status")[2])["state"]
            require(state == "RUNNING", f"Healthy producer was still processing but its consumer is {state}")
            for _ in range(20):
                status = json.loads(call("GET", failed_task + "/status")[2])
                if status["state"] == "FAILED":
                    break
                time.sleep(0.1)
            else:
                raise RuntimeError("Repeated HTTP 503 did not reach the exchange timeout")
            failure = status["failures"][0]
            require(failure["errorCode"]["name"] == "PAGE_TRANSPORT_TIMEOUT" and
                    "retry.1.1.0, buffer 0, token 0" in failure["message"] and "page GET: HTTP 503" in failure["message"],
                    f"Exchange timeout did not preserve safe retry details: {failure}")
            finish_producer.set()
            for _ in range(20):
                code, headers, _ = call("GET", task + "/results/0/0")
                require(code == 204 and headers["x-trino-task-failed"] == "false", "Healthy stream failed at EOS")
                if headers["x-trino-buffer-complete"] == "true":
                    break
            else:
                raise RuntimeError("Healthy stream did not reach EOS")
            require(len(requests) > 2 and requests[-1] == ("DELETE", output) and
                    all(item == ("GET", output + "/0") for item in requests[:-1]),
                    "Healthy empty responses advanced the result token")
            require(call("DELETE", task + "/results/0")[0] == 204, "Healthy consumer cleanup failed")

            # 占满旧实现的两个取页执行槽，本地 Task 仍应在首个 GET 超时前完成。
            occupy_exchange = True
            consumers = [f"/v1/task/retry.0.0.{attempt}" for attempt in (4, 5)]
            for consumer in consumers:
                require(call("POST", consumer, update)[0] == 200, "Blocked Remote Task was rejected")
            started_exchange.wait(3)
            empty = copy.deepcopy(document)
            empty["splitAssignments"][0]["splits"] = []
            local = "/v1/task/retry.2.0.0"
            require(call("POST", local, empty)[0] == 200, "Independent local Task was rejected")
            code, headers, _ = call("GET", local + "/results/0/0")
            require(code == 204 and headers["x-trino-buffer-complete"] == "true",
                    "Two pending Exchange GETs starved an independent local Task")
            require(call("DELETE", local + "/results/0")[0] == 204, "Local task cleanup failed")
            for consumer in consumers:
                require(call("DELETE", consumer)[0] == 200, "Blocked Remote Task cleanup failed")

            # 上游已经结束并释放缓冲，Coordinator 仍可追加 split，直到发送 noMoreSplits。
            occupy_exchange = False
            healthy_producer = True
            requests.clear()
            task = "/v1/task/retry.0.0.7"
            initial = copy.deepcopy(update)
            initial["splitAssignments"][0]["noMoreSplits"] = False
            require(call("POST", task, initial)[0] == 200, "Open RemoteSource Task was rejected")
            for _ in range(50):
                if ("DELETE", output) in requests:
                    break
                time.sleep(0.02)
            else:
                raise RuntimeError("First producer did not reach EOS")
            code, headers, _ = call("GET", task + "/results/0/0")
            require(code == 204 and headers["x-trino-buffer-complete"] == "false",
                    "Producer EOS closed the FINAL pipeline before noMoreSplits")
            late_split = copy.deepcopy(initial["splitAssignments"][0]["splits"][0])
            late_split["sequenceId"] = 2
            late_producer = "retry.1.2.0"
            late_output = f"/v1/task/{late_producer}/results/0"
            late_split["split"]["connectorSplit"]["exchangeInput"].update(
                taskId=late_producer, location=f"http://127.0.0.1:{peer.server_port}{late_output}")
            update_without_plan = copy.deepcopy(initial)
            update_without_plan["fragment"] = None
            update_without_plan["splitAssignments"][0].update(noMoreSplits=True, splits=[late_split])
            require(call("POST", task, update_without_plan)[0] == 200, "Could not finish RemoteSource assignment")
            for _ in range(50):
                code, headers, _ = call("GET", task + "/results/0/0")
                if code == 204 and headers["x-trino-buffer-complete"] == "true":
                    break
            else:
                raise RuntimeError("FINAL pipeline did not finish after noMoreSplits")
            require(call("DELETE", task + "/results/0")[0] == 204, "FINAL consumer cleanup failed")
            require(("DELETE", late_output) in requests, "FINAL did not consume the late producer")
            require(call("GET", task)[1]["x-xduckdb-final-aggregation"] == "true", "FINAL execution marker missing")
        finally:
            release_exchange.set()
            release.set()
            peer.shutdown()
            thread.join()


def fixture_auth():
    # 用固定、仅供 fixture 使用的密钥，避免依赖正在运行的 Java 进程。
    secret = "xduckdb-test-fixture"
    key = hmac.digest(hmac.digest(bytes(32), secret.encode(), "sha256"), b"internal-communication\x01", "sha256")

    def b64(value):
        return base64.urlsafe_b64encode(value).rstrip(b"=")

    payload = json.dumps({"sub": "fixture", "exp": int(time.time()) + 60}).encode()
    message = b64(b'{"alg":"HS256"}') + b"." + b64(payload)
    headers = {"X-Trino-Internal-Bearer": (message + b"." + b64(hmac.digest(key, message, "sha256"))).decode()}
    return headers, {**os.environ, "XDUCKDB_TRINO_SHARED_SECRET": secret}


def check_shutdown(executable, directory):
    headers, env = fixture_auth()
    env.update(XDUCKDB_SHUTDOWN_GRACE_SECONDS="1", XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS="3")
    node_args = ("1", "native-shutdown", "fixture")
    task = "/v1/task/shutdown.0.0.0"
    pending = request(directory / "http-fixture.parquet")
    pending["splitAssignments"][0].update(splits=[], noMoreSplits=False)
    final = copy.deepcopy(pending)
    final.pop("fragment")
    final["splitAssignments"][0]["noMoreSplits"] = True

    for drain in (True, False):
        with running_worker(executable, CATALOG, directory, node_args, env) as (port, worker):
            def call(method, path, body=None):
                return fetch(port, method, path, body, headers)

            require(call("POST", task, pending)[0] == 200, "Could not admit a Task for the shutdown test")
            require(json.loads(call("GET", "/v1/info")[2])["state"] == "ACTIVE", "Worker was not active")
            started = time.monotonic()
            worker.terminate()
            observed = False
            while time.monotonic() - started < 2 and worker.poll() is None:
                try:
                    observed = json.loads(call("GET", "/v1/info")[2])["state"] == "SHUTTING_DOWN"
                except OSError:
                    break
                if observed:
                    break
                time.sleep(0.01)
            require(observed, "SIGTERM did not expose SHUTTING_DOWN")
            require(call("POST", "/v1/task/shutdown.0.1.0", pending)[0] == 503,
                    "Worker admitted a new Task while shutting down")
            if drain:
                require(call("POST", task, final)[0] == 200, "Worker refused an existing Task update")
                code, result, _ = call("GET", task + "/results/0/0")
                require(code == 204 and result["x-trino-buffer-complete"] == "true",
                        "Worker did not complete the existing Task's result")
                require(call("DELETE", task + "/results/0")[0] == 204, "Worker refused to close the output buffer")
                require(json.loads(call("GET", task + "/status")[2])["state"] == "FINISHED", "Task did not drain")
                require(worker.wait(timeout=4) == 0, "Drained Worker did not exit cleanly")
            else:
                require(worker.wait(timeout=6) == 1, "Worker did not report a drain timeout")
                require(time.monotonic() - started >= 2.8, "Worker exited before giving the Task time to drain")


def check_concurrent_tasks(executable, directory):
    headers, env = fixture_auth()
    env["XDUCKDB_FINAL_AGGREGATION"] = "true"
    env["XDUCKDB_EXCHANGE_REQUEST_BYTES"] = "262144"
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        slow = "/v1/task/synthetic.0.0.0"
        fast = "/v1/task/synthetic.0.1.0"
        document = request(directory / "http-fixture.parquet")

        def call(method, path, body=None):
            return fetch(port, method, path, body, headers)

        check_exchange_retry(call, document)

        require(call("POST", slow, document)[0] == 200, "Slow Task was rejected")
        for _ in range(100):
            state = json.loads(call("GET", slow + "/status")[2])
            if state["outputBufferStatus"]["overutilized"]:
                break
            time.sleep(0.01)
        else:
            raise RuntimeError("Task execution must produce output before an HTTP result request")
        empty = copy.deepcopy(document)
        empty["splitAssignments"][0]["splits"] = []
        code, waiting_headers, _ = call("GET", fast + "/results/0/0")
        require(code == 204 and waiting_headers["x-trino-buffer-complete"] == "false"
                and waiting_headers["x-trino-page-end-sequence-id"] == "0",
                "A result request before TaskUpdate must return an incomplete empty page response")
        code, _, body = call("POST", fast, empty)
        require(code == 200, "A full result buffer blocked a second Task")
        instance = json.loads(body)["taskStatus"]["taskInstanceId"]
        code, result_headers, _ = call("GET", fast + "/results/0/0")
        require(code == 204 and result_headers["x-trino-buffer-complete"] == "true", "Empty Task did not reach EOS")
        require(waiting_headers["x-trino-task-instance-id"] == str(instance) == result_headers["x-trino-task-instance-id"],
                "The instance ID must survive the first TaskUpdate")
        require(call("DELETE", fast + "/results/0")[0] == 204, "Empty Task buffer did not close")
        require(json.loads(call("GET", fast + "/status")[2])["state"] == "FINISHED", "Empty Task did not finish")
        stats = json.loads(call("GET", fast)[2])["stats"]
        require(stats["createTime"] <= stats["firstStartTime"] <= stats["endTime"],
                "Task start and end timestamps must describe actual execution")
        elapsed = int(stats["elapsedTime"][:-2])
        queued = int(stats["queuedTime"][:-2])
        scheduled = int(stats["totalScheduledTime"][:-2])
        cpu = int(stats["totalCpuTime"][:-2])
        require(0 < scheduled <= elapsed and 0 < cpu <= scheduled and 0 <= queued <= elapsed,
                "Task timings must have nonzero computation and bounded queueing")
        time.sleep(0.01)
        require(json.loads(call("GET", fast)[2])["stats"] == stats,
                "A terminal Task's timings must not depend on when it is queried")
        require(json.loads(call("DELETE", slow)[2])["taskStatus"]["state"] == "CANCELED", "Slow Task did not cancel")
        status = json.loads(call("POST", fast, empty)[2])["taskStatus"]
        require(status["taskInstanceId"] == instance and status["state"] == "FINISHED", "Retry replaced terminal Task identity")

        for index in range(144):
            path = f"/v1/task/retired.0.{index}.0"
            require(call("POST", path, empty)[0] == 200, "Recent terminal records blocked admission")
            require(json.loads(call("DELETE", path)[2])["taskStatus"]["state"] == "CANCELED",
                    "Fixture Task did not enter its terminal state")
        code, terminal_headers, _ = call("GET", fast + "/results/0/0")
        require(code == 204 and terminal_headers["x-trino-buffer-complete"] == "true" and
                terminal_headers["x-trino-task-instance-id"] == str(instance),
                "Terminal buffer compaction lost EOS or Task identity")
        status = json.loads(call("POST", fast, empty)[2])["taskStatus"]
        require(status["taskInstanceId"] == instance and status["state"] == "FINISHED",
                "New admissions evicted a recent terminal Task")

        waiting = copy.deepcopy(empty)
        waiting["splitAssignments"][0]["noMoreSplits"] = False
        for index in range(16):
            require(call("POST", f"/v1/task/active.0.{index}.0", waiting)[0] == 200,
                    "Terminal records displaced an active Task")
        require(call("POST", "/v1/task/active.0.16.0", waiting)[0] == 503, "Active Task limit was bypassed")
        require(call("DELETE", "/v1/task/active.0.0.0")[0] == 200, "Active Task could not cancel")
        require(call("POST", "/v1/task/active.0.16.0", waiting)[0] == 200, "Cancel did not free an active slot")


def check_admission_and_long_poll(executable, directory):
    headers, env = fixture_auth()
    env["XDUCKDB_MAX_ACTIVE_TASKS"] = "1"
    waiting = request(directory / "http-fixture.parquet")
    waiting["splitAssignments"][0].update(splits=[], noMoreSplits=False)
    active = "/v1/task/admission.0.0.0"
    queued = "/v1/task/admission.0.1.0"
    with running_worker(executable, CATALOG, directory, ("1", "native-admission", "fixture"), env) as (port, _):
        def call(method, path, payload=None, extra=None):
            return fetch(port, method, path, payload, {**headers, **(extra or {})})

        require(call("POST", active, waiting)[0] == 200, "First Task was not admitted")
        clients = 8
        start = threading.Barrier(clients)

        def poll(index):
            start.wait()
            began = time.monotonic()
            if index % 2:
                status, _, body = call("GET", active + "/status", extra={"X-Trino-Current-Version": "100"})
                require(status == 200 and json.loads(body)["state"] == "RUNNING", "Invalid status poll response")
            else:
                status, result, _ = call("GET", active + "/results/0/0")
                require(status == 204 and result["x-trino-buffer-complete"] == "false", "Invalid empty result poll")
            return time.monotonic() - began

        with ThreadPoolExecutor(max_workers=clients) as pool:
            times = sorted(pool.map(poll, range(clients)))
        require(times[3] < 0.16 and times[-1] >= 0.18,
                f"Concurrent status and result polls did not share the wait budget: {times}")

        metrics = "/v1/xduckdb/metrics"
        require(fetch(port, "GET", metrics)[0] == 401, "Worker metrics accepted unauthenticated access")
        code, _, body = call("GET", metrics)
        require(code == 200, "Worker metrics are unavailable")
        before = json.loads(body)["task_http_503"]
        code, response_headers, _ = call("POST", queued, waiting)
        require(code == 503 and response_headers["x-xduckdb-unavailable-reason"] == "active_task_limit",
                "Configured active Task limit must identify its rejection")
        code, response_headers, _ = call("GET", queued + "/status")
        require(code == 503 and response_headers["x-xduckdb-unavailable-reason"] == "task_not_registered",
                "Status requests must identify that Task registration is pending")
        _, pending, _ = call("GET", queued + "/results/0/0")
        require(call("POST", active, waiting)[0] == 200, "Active Task update was rejected at capacity")
        after = json.loads(call("GET", metrics)[2])["task_http_503"]
        require(after == {**before, "active_task_limit": before["active_task_limit"] + 1,
                          "task_not_registered": before["task_not_registered"] + 1},
                f"Unexpected Worker Task rejection counters: {before} → {after}")
        require(call("DELETE", active)[0] == 200, "Could not cancel the admitted Task")
        status, _, body = call("POST", queued, waiting)
        require(status == 200 and str(json.loads(body)["taskStatus"]["taskInstanceId"]) ==
                pending["x-trino-task-instance-id"], "A retry after capacity release lost the reserved Task identity")
        require(call("DELETE", queued)[0] == 200, "Could not cancel the replacement Task")


def check_slow_scan_http_progress(executable, directory, httpfs):
    """让一个真实 Parquet 读取停在 S3，再验证无关 Task 和节点控制请求可用。"""
    storage_started = threading.Event()
    release_storage = threading.Event()
    file = directory / "http-fixture.parquet"
    payload = file.read_bytes()

    class Storage(BaseHTTPRequestHandler):
        def do_HEAD(self):
            storage_started.set()
            if release_storage.wait(10):
                self.send_response(200)
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
            else:
                self.send_error(503)

        def do_GET(self):
            first, last = 0, len(payload) - 1
            range_header = self.headers.get("Range")
            if range_header:
                start, end = range_header[len("bytes="):].split("-")
                first, last = int(start), int(end)
            self.send_response(206 if range_header else 200)
            if range_header:
                self.send_header("Content-Range", f"bytes {first}-{last}/{len(payload)}")
            self.send_header("Content-Length", str(last - first + 1))
            self.end_headers()
            self.wfile.write(payload[first:last + 1])

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(("127.0.0.1", 0), Storage) as storage:
        server = threading.Thread(target=storage.serve_forever)
        server.start()
        try:
            headers, env = fixture_auth()
            env.update(XDUCKDB_HTTPFS_EXTENSION=str(httpfs), XDUCKDB_S3_USE_SSL="false",
                       XDUCKDB_S3_PREFIX="s3://fixture/", XDUCKDB_S3_ENDPOINT=f"127.0.0.1:{storage.server_port}",
                       AWS_ACCESS_KEY_ID="test-reader", AWS_SECRET_ACCESS_KEY="fixture", AWS_REGION="us-east-1")
            document = request(file)
            split = document["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]
            split["path"] = "s3://fixture/http-fixture.parquet"
            scheme = document["fragment"]["outputPartitioningScheme"]
            scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="BROADCAST")
            document["outputIds"].update(type="BROADCAST", noMoreBufferIds=False)
            finalize = copy.deepcopy(document)
            finalize["fragment"] = None
            finalize["splitAssignments"] = []
            finalize["outputIds"].update(version=2, noMoreBufferIds=True)
            slow = "/v1/task/slow.0.0.0"
            independent = "/v1/task/independent.0.0.0"
            waiting = request(file)
            waiting["splitAssignments"][0].update(splits=[], noMoreSplits=False)
            with running_worker(executable, CATALOG, directory, ("1", "native-slow", "fixture"), env) as (port, _):
                def call(method, path, body=None, extra=None):
                    return fetch(port, method, path, body, {**headers, **(extra or {})})

                require(call("POST", independent, waiting)[0] == 200, "Independent Task was not admitted")
                code, _, initial = call("POST", slow, document)
                require(code == 200, "Slow scan Task was not admitted")
                initial = json.loads(initial)["taskStatus"]
                require(storage_started.wait(5), "Slow scan did not reach the object store")

                requests = [slow + "/results/0/0"] * 4
                ready = threading.Barrier(len(requests) + 1)

                def send(path):
                    ready.wait()
                    return call("GET", path)[0]

                with ThreadPoolExecutor(max_workers=len(requests) + 1) as clients:
                    polls = [clients.submit(send, item) for item in requests]
                    ready.wait()
                    try:
                        # 让这批请求先进入 HTTP 处理线程，然后探测节点状态。
                        time.sleep(0.2)
                        control = clients.submit(call, "GET", "/v1/info")
                        try:
                            code, _, _ = control.result(timeout=2)
                        except FutureTimeout as error:
                            raise RuntimeError("Slow scan stalled node discovery") from error
                        require(code == 200, "Unexpected node discovery response")
                        require(call("GET", independent + "/status")[0] == 200,
                                "Slow scan stalled an independent Task")
                        completed, _ = wait(polls, timeout=0.2)
                        require(not completed, "Four Page readers must occupy the shared Task wait slots")
                        version = {"X-Trino-Current-Version": str(initial["version"])}
                        code, _, body = call("GET", slow + "/status", extra=version)
                        require(code == 200, "A registered Task status must survive saturated wait slots")
                        status = json.loads(body)
                        require(status["taskId"] == initial["taskId"] and
                                status["taskInstanceId"] == initial["taskInstanceId"] and
                                status["version"] >= initial["version"] and status["state"] == "RUNNING",
                                "Status snapshot changed the registered Task identity or invented a terminal state")
                        code, _, body = call("GET", slow)
                        require(code == 200 and json.loads(body)["taskStatus"] == status,
                                "TaskInfo must expose the same status while execution holds the Task lock")
                        code, page, body = call("GET", slow + "/results/0/0")
                        require(code == 204 and not body and page["x-trino-page-sequence-id"] == "0" and
                                page["x-trino-page-end-sequence-id"] == "0" and
                                page["x-trino-buffer-complete"] == "false" and
                                page["x-trino-task-failed"] == "false", "Busy Page GET changed Trino's token contract")
                        update = clients.submit(call, "POST", slow, finalize)
                        done, _ = wait([update], timeout=0.2)
                        require(not done, "Final broadcast update had no reserved Task wait slot")
                        require(call("POST", slow, finalize)[0] == 503, "Reserved Task update wait slot is not bounded")
                        require(call("GET", "/v1/info")[0] == 200, "Task update stalled node discovery")
                    finally:
                        release_storage.set()
                    for result in polls:
                        require(result.result() in (200, 204, 503), "Unexpected response during Task contention")
                code, _, body = update.result()
                require(code == 200 and json.loads(body)["taskStatus"]["outputBufferStatus"]["outputBuffersVersion"] == 2,
                        "The admitted broadcast update did not apply its final version")
                require(call("POST", slow, finalize)[0] == 200, "Task update could not be retried after contention")
                require(call("DELETE", slow)[0] == 200, "Slow Task could not be canceled after storage recovered")
                require(call("DELETE", independent)[0] == 200, "Independent Task could not be canceled")
                print("Slow S3 scan left HTTP processing capacity for node discovery and another Task: PASS")
        finally:
            release_storage.set()
            storage.shutdown()
            server.join()


def check_partitioned_task(port, file):
    document = request(file)
    fragment = document["fragment"]
    key = {"name": "id", "type": "bigint"}
    fragment["root"] = {"@type": "aggregation", "id": "18", "step": "PARTIAL",
                        "aggregations": {}, "preGroupedSymbols": [],
                        "groupingSets": {"groupingKeys": [key], "groupingSetCount": 1, "globalGroupingSets": []},
                        "source": fragment["root"]}
    scheme = fragment["outputPartitioningScheme"]
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="HASH")
    scheme["partitioning"]["arguments"] = [{"expression": {"@type": "reference", **key}}]
    scheme["bucketToPartition"] = [0, 1]
    document["outputIds"]["buffers"]["1"] = 1
    require(fetch(port, "POST", TASK, document)[0] == 200, "HASH Task was rejected")
    require(fetch(port, "GET", TASK + "/results/2/0")[0] == 404, "Undeclared buffer was opened")
    update = copy.deepcopy(document)
    update["outputIds"]["buffers"].pop("1")
    require(fetch(port, "POST", TASK, update)[0] == 400, "A finalized buffer map was replaced")
    second = TASK + "/results/1"
    require(fetch(port, "GET", second + "/0")[0] == 200, "First partition prevented the second from publishing")
    require(fetch(port, "DELETE", RESULT[:-1])[0] == 204, "Early close of the first partition failed")
    require(json.loads(fetch(port, "GET", TASK + "/status")[2])["state"] != "FINISHED",
            "Closing one output finalized the whole Task")

    def expected_partition(value):
        mask = (1 << 64) - 1
        mixed = (value * 0xc2b2ae3d27d4eb4f) & mask
        raw = (((mixed << 31) | (mixed >> 33)) * 0x9e3779b185ebca87) & mask
        return ((raw ^ (raw >> 32)) & 0xffffffff) >> 31

    expected = {value for value in range(ROWS) if value != 1 and expected_partition(value) == 1}
    token = 0
    for _ in range(500):
        code, headers, payload = fetch(port, "GET", second + f"/{token}")
        require(code in (200, 204) and headers["x-trino-task-failed"] == "false", "Second partition failed")
        if code == 200:
            for value in rows_in_response(payload):
                require(value in expected, "Partition returned an unexpected or duplicate row")
                expected.remove(value)
            token = int(headers["x-trino-page-end-sequence-id"])
        if headers["x-trino-buffer-complete"] == "true":
            break
    else:
        raise RuntimeError("Remaining partition never reached EOS")
    require(not expected, "Early close of another partition lost rows")
    require(fetch(port, "DELETE", second)[0] == 204, "Second partition did not close")
    require(json.loads(fetch(port, "GET", TASK + "/status")[2])["state"] == "FINISHED", "HASH Task did not finish")


def check_arbitrary_task(port, file):
    document = request(file)
    scheme = document["fragment"]["outputPartitioningScheme"]
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="ROUND_ROBIN")
    scheme["bucketToPartition"] = [0, 1]
    document["outputIds"].update(type="ARBITRARY", buffers={"0": 0, "1": 1})
    require(fetch(port, "POST", TASK, document)[0] == 200, "ARBITRARY Task was rejected")
    require(fetch(port, "DELETE", RESULT[:-1])[0] == 204, "Unused arbitrary consumer did not close")
    second = TASK + "/results/1"
    token = 0
    rows = []
    for _ in range(250):
        code, headers, payload = fetch(port, "GET", second + f"/{token}")
        require(code in (200, 204) and headers["x-trino-task-failed"] == "false", "Arbitrary consumer failed")
        if code == 200:
            if token == 0:
                require(fetch(port, "GET", second + "/0")[2] == payload, "Retry changed arbitrary page assignment")
            rows.extend(rows_in_response(payload))
            token = int(headers["x-trino-page-end-sequence-id"])
        if headers["x-trino-buffer-complete"] == "true":
            break
    else:
        raise RuntimeError("Arbitrary consumer never reached EOS")
    require(rows == list(range(170000)), "Closing an idle arbitrary consumer lost or duplicated rows")
    require(fetch(port, "DELETE", second)[0] == 204, "Arbitrary consumer did not close")
    require(json.loads(fetch(port, "GET", TASK + "/status")[2])["state"] == "FINISHED", "ARBITRARY Task did not finish")


def check_broadcast_task(port, file):
    document = request(file)
    scheme = document["fragment"]["outputPartitioningScheme"]
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="BROADCAST")
    document["outputIds"].update(type="BROADCAST", buffers={}, noMoreBufferIds=False, version=0)
    require(fetch(port, "POST", TASK, document)[0] == 200, "Initial empty broadcast registration failed")
    registered = copy.deepcopy(document)
    registered["fragment"] = None
    registered["splitAssignments"] = []
    registered["outputIds"].update(buffers={"1": 0}, version=1)
    require(fetch(port, "POST", TASK, registered)[0] == 200, "Broadcast subscriber registration failed")
    first = TASK + "/results/1"
    code, headers, payload = fetch(port, "GET", first + "/0")
    require(code == 200, "Early broadcast subscriber did not receive data")
    first_token = int(headers["x-trino-page-end-sequence-id"])
    require(fetch(port, "GET", first + f"/{first_token}/acknowledge")[0] == 200, "Broadcast ACK failed")
    require(fetch(port, "GET", first + "/0")[0] == 204, "Acknowledged token was replayed")
    require(fetch(port, "DELETE", first)[0] == 204, "Early subscriber failed to close")
    second = TASK + "/results/5"
    require(fetch(port, "GET", second + "/0")[2] == payload, "Late broadcast subscriber missed the acknowledged prefix")
    require(fetch(port, "POST", TASK, registered)[0] == 200, "Repeated broadcast update failed")
    final = copy.deepcopy(registered)
    final["outputIds"].update(noMoreBufferIds=True, version=2)
    require(fetch(port, "POST", TASK, final)[0] == 400, "Final update dropped a consumer that already pulled pages")
    final["outputIds"]["buffers"]["5"] = 0
    require(fetch(port, "POST", TASK, final)[0] == 200, "Final sparse broadcast registration failed")
    require(fetch(port, "POST", TASK, registered)[0] == 200, "Stale buffer update failed")
    require(fetch(port, "GET", TASK + "/results/6/0")[0] == 404, "Post-finalization consumer was admitted")
    token = 0
    rows = []
    for _ in range(250):
        code, headers, payload = fetch(port, "GET", second + f"/{token}")
        require(code in (200, 204) and headers["x-trino-task-failed"] == "false", "Broadcast consumer failed")
        if code == 200:
            rows.extend(rows_in_response(payload))
            token = int(headers["x-trino-page-end-sequence-id"])
        if headers["x-trino-buffer-complete"] == "true":
            break
    else:
        raise RuntimeError("Broadcast consumer never reached EOS")
    require(rows == list(range(170000)), "Late broadcast subscriber lost or duplicated rows")
    require(fetch(port, "DELETE", second)[0] == 204, "Late subscriber failed to close")
    require(json.loads(fetch(port, "GET", TASK + "/status")[2])["state"] == "FINISHED", "BROADCAST Task did not finish")


def check_broadcast_sealing(executable, directory):
    headers, env = fixture_auth()
    document = request(directory / "broadcast-http-fixture.parquet")
    handle = document["fragment"]["outputPartitioningScheme"]["partitioning"]["handle"]["connectorHandle"]
    handle.update(partitioning="FIXED", function="BROADCAST")
    document["outputIds"].update(type="BROADCAST", noMoreBufferIds=False)
    task = "/v1/task/broadcast.0.0.0"
    first = task + "/results/0"
    second = task + "/results/1"
    with running_worker(executable, CATALOG, directory, ("1", "native-broadcast", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            return fetch(port, method, path, body, headers)

        require(call("POST", task, document)[0] == 200, "Broadcast producer was not admitted")
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            code, _, body = call("GET", task)
            if code == 200:
                info = json.loads(body)
                if info["taskStatus"]["state"] == "FLUSHING":
                    break
            time.sleep(0.01)
        else:
            raise RuntimeError("Broadcast producer did not exhaust its input")

        code, page, data = call("GET", first + "/0")
        require(code == 200 and list(rows_in_response(data)) == [0, 1, 2], "Broadcast stalled or changed rows before sealing")
        token = page["x-trino-page-end-sequence-id"]
        code, waiting, _ = call("GET", first + "/" + token)
        require(code == 204 and waiting["x-trino-buffer-complete"] == "false" and
                waiting["x-trino-page-end-sequence-id"] == token,
                "Broadcast announced EOS before the coordinator sealed its consumers")
        require(info["taskStatus"]["outputBufferStatus"]["overutilized"],
                "Coordinator was not told that broadcast needs to finish scheduling its consumers")
        code, _, replay = call("GET", second + "/0")
        require(code == 200 and replay == data, "Late consumer missed broadcast pages before sealing")

        final = {**document, "fragment": None, "splitAssignments": []}
        final["outputIds"] = {**document["outputIds"], "version": 2, "noMoreBufferIds": True, "buffers": {"0": 0, "1": 0}}
        code, _, body = call("POST", task, final)
        require(code == 200 and not json.loads(body)["taskStatus"]["outputBufferStatus"]["overutilized"],
                "Final broadcast configuration did not release the scheduling wait")
        for consumer_path in (first, second):
            code, eos, _ = call("GET", consumer_path + "/" + token)
            require(code == 204 and eos["x-trino-buffer-complete"] == "true" and
                    eos["x-trino-page-end-sequence-id"] == token, "Sealed broadcast did not return EOS at the same token")
            require(call("DELETE", consumer_path)[0] == 204, "Broadcast consumer did not close")
        code, _, body = call("DELETE", task + "?abort=false")
        require(code == 200 and json.loads(body)["taskStatus"]["state"] == "FINISHED",
                "Coordinator cleanup changed the terminal state of a drained broadcast")


def check_final_aggregation_over_join(executable, directory):
    """回放 FINAL 聚合直接消费本地 Join，且最外层 Join 使用上一个 Join 的右输入。"""
    key = {"name": "key", "type": "integer"}

    def remote(node, partition):
        return {"@type": "remoteSource", "id": node, "sourceFragmentIds": [str(partition)],
                "outputs": [key], "retryPolicy": "NONE", "exchangeType": "REPARTITION"}

    def join(node, left, right):
        return {"@type": "join", "id": node, "type": "INNER", "distributionType": "PARTITIONED",
                "left": left, "right": right, "criteria": [{"left": key, "right": key}],
                "leftOutputSymbols": [key], "rightOutputSymbols": [], "dynamicFilters": {},
                "maySkipOutputDuplicates": False}

    def repartition(source):
        return {"@type": "exchange", "id": "exchange-" + source["id"], "type": "REPARTITION", "scope": "LOCAL", "inputs": [[key]],
                "sources": [source], "partitioningScheme": {
                    "partitioning": {"handle": {"connectorHandle": {"partitioning": "FIXED", "function": "HASH"},
                                                "scaleWriters": False},
                                     "arguments": [{"expression": {"@type": "reference", **key}}]},
                    "outputLayout": [key], "replicateNullsAndAny": False}}

    document = request(directory / "http-fixture.parquet")
    fragment = document["fragment"]
    fragment["partitionedSources"] = []
    fragment["outputPartitioningScheme"]["outputLayout"] = [key]
    fragment["root"] = {
        "@type": "aggregation", "id": "final", "step": "FINAL", "aggregations": {}, "preGroupedSymbols": [],
        "groupingSets": {"groupingKeys": [key], "groupingSetCount": 1, "globalGroupingSets": []},
        "source": repartition(join("outer", remote("a", 1),
                                    repartition(join("inner", remote("b", 2), remote("c", 3))))),
    }
    document["splitAssignments"] = []
    headers, env = fixture_auth()
    env["XDUCKDB_SHUTDOWN_GRACE_SECONDS"] = "1"
    env["XDUCKDB_JOIN_PIPELINE"] = "true"
    with running_worker(executable, CATALOG, directory, ("1", "native-join", "fixture"), env) as (port, _):
        task = "/v1/task/localjoin.0.0.0"
        code, _, body = fetch(port, "POST", task, document, headers)
        require(code == 200, f"FINAL over a right-side Join pipeline was rejected: {body!r}")
        _, waiting, _ = fetch(port, "GET", task + "/results/0/0", headers=headers)
        require(waiting["x-trino-buffer-complete"] == "false", "Open Join inputs were closed before noMoreSplits")
        update = copy.deepcopy(document)
        update["fragment"] = None
        update["splitAssignments"] = [{"planNodeId": node, "noMoreSplits": True, "splits": []} for node in ("a", "b", "c")]
        require(fetch(port, "POST", task, update, headers)[0] == 200, "Failed to seal Join inputs")
        for _ in range(20):
            code, eos, _ = fetch(port, "GET", task + "/results/0/0", headers=headers)
            require(code == 204 and eos["x-trino-task-failed"] == "false", "Empty Join failed")
            if eos["x-trino-buffer-complete"] == "true":
                break
        else:
            raise RuntimeError("Empty Join did not reach EOS")
        require(fetch(port, "DELETE", task + "/results/0", headers=headers)[0] == 204, "Join buffer did not close")
        _, response, body = fetch(port, "GET", task, headers=headers)
        require(response["x-xduckdb-pipeline-joins"] == "2" and json.loads(body)["taskStatus"]["state"] == "FINISHED",
                "Task did not complete both DuckDB Joins")
        canceled = task + "1"
        require(fetch(port, "POST", canceled, document, headers)[0] == 200, "Could not start a waiting Join")
        _, waiting, _ = fetch(port, "GET", canceled + "/results/0/0", headers=headers)
        require(waiting["x-trino-buffer-complete"] == "false", "Waiting Join completed before cancellation")
        require(fetch(port, "DELETE", canceled, headers=headers)[0] == 200, "Could not cancel the waiting Join")
        _, response, body = fetch(port, "GET", canceled, headers=headers)
        require(response["x-xduckdb-pipeline-joins"] == "0" and json.loads(body)["taskStatus"]["state"] == "CANCELED",
                "Canceled Join must keep its terminal state")


def check_broadcast_join_progress(executable, directory):
    """使每个广播生产者在两个消费者确认首批数据后才能继续。"""
    headers, env = fixture_auth()
    env.update(XDUCKDB_JOIN_PIPELINE="true", XDUCKDB_SHUTDOWN_GRACE_SECONDS="1")
    document = request(directory / "broadcast-http-fixture.parquet")
    key = document["fragment"]["outputPartitioningScheme"]["outputLayout"][0]
    scan = document["fragment"]["root"]
    scan["table"]["connectorHandle"].update(specId=0, partitionSpecJsons={"0": '{"spec-id":0,"fields":[]}'})
    document["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["specId"] = 0

    def join(node, left, stage):
        right = {"name": "build_" + node, "type": "bigint"}
        return {"@type": "join", "id": node, "type": "INNER", "distributionType": "REPLICATED",
                "left": left, "criteria": [{"left": key, "right": right}],
                "leftOutputSymbols": [key], "rightOutputSymbols": [], "dynamicFilters": {},
                "maySkipOutputDuplicates": False, "right": {
                    "@type": "remoteSource", "id": f"remote-{node}", "sourceFragmentIds": [str(stage)],
                    "outputs": [right], "retryPolicy": "NONE", "exchangeType": "REPLICATE",
                }}

    with running_worker(executable, CATALOG, directory, ("1", "native-broadcast-join", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            return fetch(port, method, path, body, headers)

        source = "/v1/task/broadcastfixture.0.0.0"
        require(call("POST", source, document)[0] == 200, "Could not prepare the broadcast Page fixture")
        for _ in range(25):
            code, page, payload = call("GET", source + "/results/0/0")
            if code != 204 or page["x-trino-task-failed"] == "true":
                break
        require(code == 200 and page["x-trino-page-end-sequence-id"] == "1" and
                list(rows_in_response(payload)) == [0, 1, 2],
                f"Fixture must produce exactly one three-row Page: {code}, {call('GET', source)[2]!r}")
        require(call("DELETE", source + "/results/0")[0] == 204, "Fixture Page buffer did not close")

        first_reads = {}
        acknowledgements = {1: set(), 2: set()}
        closed = set()
        lock = threading.Lock()

        class BroadcastPeer(BaseHTTPRequestHandler):
            def do_GET(self):
                task, _, buffer_id, sequence = self.path.split("/")[-4:]
                stage = int(task.split(".")[1])
                consumer, token = int(buffer_id), int(sequence)
                with lock:
                    first_reads.setdefault(consumer, stage)
                    if token:
                        acknowledgements[stage].add(consumer)
                    released = len(acknowledgements[stage]) == 2
                send_page = token == 0 or (token == 1 and released)
                self.send_response(200 if send_page else 204)
                self.send_header("X-Trino-Task-Instance-Id", "1")
                self.send_header("X-Trino-Page-Sequence-Id", str(token))
                self.send_header("X-Trino-Page-End-Sequence-Id", str(token + int(send_page)))
                self.send_header("X-Trino-Buffer-Complete", str(token == 2).lower())
                self.send_header("X-Trino-Task-Failed", "false")
                if send_page:
                    self.send_header("Content-Type", "application/x-trino-pages")
                self.end_headers()
                if send_page:
                    self.wfile.write(payload)

            def do_DELETE(self):
                task, _, consumer = self.path.split("/")[-3:]
                with lock:
                    closed.add((int(task.split(".")[1]), int(consumer)))
                self.send_response(204)
                self.end_headers()

            def log_message(self, *args):
                pass

        with ThreadingHTTPServer(("127.0.0.1", 0), BroadcastPeer) as peer:
            thread = threading.Thread(target=peer.serve_forever)
            thread.start()
            consumers = []
            try:
                # 两条等价 Join 树交换 build 输入顺序，强制覆盖不同输入间的背压。
                for consumer, stages in enumerate(((1, 2), (2, 1))):
                    task = f"/v1/task/broadcastjoin.3.{consumer}.0"
                    consumers.append(task)
                    update = copy.deepcopy(document)
                    root = document["fragment"]["root"]
                    for node, stage in zip(("inner", "outer"), stages):
                        root = join(node, root, stage)
                        producer = f"broadcastjoin.{stage}.0.0"
                        location = f"http://127.0.0.1:{peer.server_port}/v1/task/{producer}/results/{consumer}"
                        plan_node = f"remote-{node}"
                        update["splitAssignments"].append({
                            "planNodeId": plan_node, "noMoreSplits": True, "splits": [{
                                "sequenceId": stage + 1, "planNodeId": plan_node, "split": {
                                    "catalogHandle": "$remote:normal:remote",
                                    "connectorSplit": {"@type": "system:io.trino.split.RemoteSplit", "exchangeInput": {
                                        "@type": "direct", "taskId": producer, "location": location,
                                    }},
                                },
                            }],
                        })
                    update["fragment"]["root"] = root
                    code, _, body = call("POST", task, update)
                    require(code == 200, f"Could not register the broadcast Join: {body!r}")

                def collect(task):
                    token = 0
                    rows = []
                    deadline = time.monotonic() + 4
                    while time.monotonic() < deadline:
                        code, page, body = call("GET", f"{task}/results/0/{token}")
                        require(code in (200, 204) and page["x-trino-task-failed"] == "false",
                                "Broadcast Join failed while producing results")
                        if code == 200:
                            rows.extend(rows_in_response(body))
                            token = int(page["x-trino-page-end-sequence-id"])
                        if page["x-trino-buffer-complete"] == "true":
                            require(call("DELETE", task + "/results/0")[0] == 204, "Join output did not close")
                            return sorted(rows)
                    with lock:
                        raise RuntimeError(f"Broadcast Join stopped advancing: {first_reads}, {acknowledgements}")

                with ThreadPoolExecutor(max_workers=2) as executor:
                    require(list(executor.map(collect, consumers)) == [[0] * 4 + [1] * 4 + [2] * 4] * 2,
                            "Broadcast Join lost or duplicated rows")
                require(closed == {(1, 0), (1, 1), (2, 0), (2, 1)}, "Consumers did not close all broadcast inputs")
                for task in consumers:
                    _, info_headers, body = call("GET", task)
                    require(info_headers["x-xduckdb-pipeline-joins"] == "2" and
                            json.loads(body)["taskStatus"]["state"] == "FINISHED",
                            "Broadcast Join did not finish both DuckDB joins")

                # 将同一份三行 Page 下发给标量输入。整个 Task 应失败，结果缓冲不能泄露部分行。
                scalar_task = "/v1/task/scalarbroadcast.3.0.0"
                consumers.append(scalar_task)
                update = copy.deepcopy(document)
                scalar = join("scalar", update["fragment"]["root"], 1)
                scalar["criteria"] = []
                update["fragment"]["root"] = scalar
                producer = "scalarbroadcast.1.0.0"
                node = scalar["right"]["id"]
                update["splitAssignments"].append({
                    "planNodeId": node, "noMoreSplits": True, "splits": [{
                        "sequenceId": 2, "planNodeId": node, "split": {
                            "catalogHandle": "$remote:normal:remote",
                            "connectorSplit": {"@type": "system:io.trino.split.RemoteSplit", "exchangeInput": {
                                "@type": "direct", "taskId": producer,
                                "location": f"http://127.0.0.1:{peer.server_port}/v1/task/{producer}/results/0",
                            }},
                        },
                    }],
                })
                require(call("POST", scalar_task, update)[0] == 200, "Could not register scalar broadcast")
                for _ in range(20):
                    code, page, body = call("GET", scalar_task + "/results/0/0")
                    require(code == 204 and not body, "Invalid scalar broadcast produced rows")
                    if page["x-trino-task-failed"] == "true":
                        break
                else:
                    raise RuntimeError("Scalar broadcast did not reject a multirow response")
                _, _, body = call("GET", scalar_task)
                require(json.loads(body)["taskStatus"]["state"] == "FAILED", "Invalid scalar Task did not fail")
            finally:
                for task in consumers:
                    call("DELETE", task)
                peer.shutdown()
                thread.join()


def main():
    with tempfile.TemporaryDirectory(prefix="local-http-", dir=os.getcwd()) as name:
        subprocess.run([sys.argv[2], "--make-fixture"], cwd=name, check=True, timeout=30)
        if len(sys.argv) == 4:
            if sys.argv[3] == "--broadcast-join":
                check_broadcast_join_progress(sys.argv[1], Path(name))
                return
            check_slow_scan_http_progress(sys.argv[1], Path(name), Path(sys.argv[3]).resolve(strict=True))
            return
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check(port, Path(name) / "http-fixture.parquet")
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check_partitioned_task(port, Path(name) / "http-fixture.parquet")
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check_arbitrary_task(port, Path(name) / "hash-http-fixture.parquet")
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check_broadcast_task(port, Path(name) / "hash-http-fixture.parquet")
        check_broadcast_sealing(sys.argv[1], Path(name))
        check_concurrent_tasks(sys.argv[1], Path(name))
        check_admission_and_long_poll(sys.argv[1], Path(name))
        check_final_aggregation_over_join(sys.argv[1], Path(name))
        check_broadcast_join_progress(sys.argv[1], Path(name))
        check_shutdown(sys.argv[1], Path(name))


if __name__ == "__main__":
    main()
