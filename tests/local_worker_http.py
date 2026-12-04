"""通过回环 HTTP 验证客户端如何读取、确认和关闭本地 Iceberg Task。"""

import copy
import base64
from contextlib import contextmanager
import hmac
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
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
            yield int(worker.stdout.readline())
        finally:
            worker.terminate()
            try:
                worker.wait(timeout=5)
            except subprocess.TimeoutExpired:
                worker.kill()


def check_exchange_retry(call, document):
    # 对同一个结果 token 注入暂时不可用，然后返回空输入的 EOS。
    statuses = [408, 429, 502, 503, 504, 204]
    requests = []
    producer = "retry.1.0.0"
    output = f"/v1/task/{producer}/results/0"

    class Peer(BaseHTTPRequestHandler):
        def do_GET(self):
            index = len(requests)
            requests.append(("GET", self.path))
            status = statuses[index] if index < len(statuses) else 400
            self.send_response(status)
            if status == 204:
                self.send_header("X-Trino-Task-Instance-Id", "17")
                self.send_header("X-Trino-Page-Sequence-Id", "0")
                self.send_header("X-Trino-Page-End-Sequence-Id", "0")
                self.send_header("X-Trino-Buffer-Complete", "true")
                self.send_header("X-Trino-Task-Failed", "false")
            self.end_headers()

        def do_DELETE(self):
            requests.append(("DELETE", self.path))
            self.send_response(204)
            self.end_headers()

        def log_message(self, *args):
            pass

    with HTTPServer(("127.0.0.1", 0), Peer) as peer:
        thread = threading.Thread(target=peer.serve_forever)
        thread.start()
        try:
            update = copy.deepcopy(document)
            fragment = update["fragment"]
            key = fragment["outputPartitioningScheme"]["outputLayout"][0]
            fragment["partitionedSources"] = []
            fragment["root"] = {
                "@type": "aggregation", "step": "FINAL", "aggregations": {}, "preGroupedSymbols": [],
                "groupingSets": {"groupingKeys": [key], "groupingSetCount": 1, "globalGroupingSets": []},
                "source": {"@type": "remoteSource", "id": "17", "sourceFragmentIds": ["1"],
                           "outputs": [key], "retryPolicy": "NONE", "exchangeType": "REPARTITION"},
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
                require(call("DELETE", task + "/results/0")[0] == 204, "Consumer cleanup failed")
        finally:
            peer.shutdown()
            thread.join()


def check_concurrent_tasks(executable, directory):
    # 用固定、仅供 fixture 使用的密钥，避免依赖正在运行的 Java 进程。
    secret = "xduckdb-test-fixture"
    key = hmac.digest(hmac.digest(bytes(32), secret.encode(), "sha256"), b"internal-communication\x01", "sha256")

    def b64(value):
        return base64.urlsafe_b64encode(value).rstrip(b"=")

    payload = json.dumps({"sub": "fixture", "exp": int(time.time()) + 60}).encode()
    message = b64(b'{"alg":"HS256"}') + b"." + b64(payload)
    headers = {"X-Trino-Internal-Bearer": (message + b"." + b64(hmac.digest(key, message, "sha256"))).decode()}
    env = {**os.environ, "XDUCKDB_TRINO_SHARED_SECRET": secret}
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as port:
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

    expected = {value for value in range(170000) if expected_partition(value) == 1}
    token = 0
    for _ in range(250):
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


def main():
    with tempfile.TemporaryDirectory(prefix="local-http-", dir=os.getcwd()) as name:
        subprocess.run([sys.argv[2], "--make-fixture"], cwd=name, check=True, timeout=30)
        with running_worker(sys.argv[1], CATALOG, name) as port:
            check(port, Path(name) / "http-fixture.parquet")
        with running_worker(sys.argv[1], CATALOG, name) as port:
            check_partitioned_task(port, Path(name) / "hash-http-fixture.parquet")
        check_concurrent_tasks(sys.argv[1], Path(name))


if __name__ == "__main__":
    main()
