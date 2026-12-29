"""通过回环 HTTP 验证客户端如何读取、确认和关闭本地 Iceberg Task。"""

import copy
import base64
from concurrent.futures import ThreadPoolExecutor, TimeoutError as FutureTimeout, wait
from contextlib import ExitStack, contextmanager
import hmac
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace


TASK = "/v1/task/local"
RESULT = TASK + "/results/0/"
ROWS = 1_000_000
CATALOG = "lake:normal:fixture"


def require(ok, message):
    """断言测试条件成立；失败时抛出带上下文的 RuntimeError。"""
    if not ok:
        raise RuntimeError(message)


def task_timing(headers):
    """从响应头解析并校验 XDuckDB Task 计时快照。响应头缺失、JSON 非法或字段类型错误时直接失败，不返回半份计时数据。"""
    require("x-xduckdb-task-timing" in headers, "Full TaskInfo must expose XDuckDB timing")
    return json.loads(headers["x-xduckdb-task-timing"])


def fetch(port, method, path, payload=None, headers=None):
    """发起一次 HTTP GET 请求，返回状态码、响应头和响应体。"""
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
    """构造符合 Trino TaskUpdate 合同的测试请求体。"""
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
    """按 Trino 非压缩 LONG_ARRAY Page 帧逐块解码 BIGINT，并生成行值或 None。输入字节越界、magic、行数、null bitmap 或帧尾不一致时抛出断言错误。"""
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
    """执行一组聚焦合同断言，失败时立即抛出异常。"""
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
    """启动本地 Worker 子进程并读取其绑定端口，上下文退出时先 SIGTERM 等待 5 秒，仍未退出则 SIGKILL，避免测试残留进程。"""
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


def final_count_update(document, producer, location):
    """把单行扫描 Task 改造成消费指定 Direct Exchange producer 的 FINAL COUNT 聚合 Task，返回深拷贝请求；调用方负责提交并验证结果。"""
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
            "@type": "direct", "taskId": producer, "location": location}}}
    return update


def check_exchange_resource_failure(executable, directory):
    """用可控回环 Peer 复现上游失败、瞬时状态和重试顺序，验证 Consumer 分类、权威错误保留、内存清零及请求序列。"""
    producer = "upstream.1.0.0"
    status_path = f"/v1/task/{producer}/status"
    output = f"/v1/task/{producer}/results/0"
    requests = []
    status_replies = []
    page_instances = []

    class Peer(BaseHTTPRequestHandler):
        """可编排的上游 Exchange Peer，返回失败头、状态码序列和 Page 实例，用于验证资源失败分类。"""
        def do_GET(self):
            """处理 HTTP GET 请求，按当前测试场景返回固定响应、代理上游或模拟等待。"""
            requests.append(self.path)
            if self.path == output + "/0":
                page_index = min(requests.count(self.path) - 1, len(page_instances) - 1)
                self.send_response(204)
                self.send_header("X-Trino-Task-Instance-Id", str(page_instances[page_index]))
                self.send_header("X-Trino-Page-Sequence-Id", "0")
                self.send_header("X-Trino-Page-End-Sequence-Id", "0")
                self.send_header("X-Trino-Buffer-Complete", "false")
                self.send_header("X-Trino-Task-Failed", "true")
                self.end_headers()
                return
            if self.path == status_path and status_replies:
                code, payload = status_replies.pop(0)
                self.send_response(code)
                self.end_headers()
                self.wfile.write(payload)
                return
            self.send_error(404)

        def log_message(self, *args):
            """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
            pass

    headers, env = fixture_auth()
    env["XDUCKDB_FINAL_AGGREGATION"] = "true"
    env["XDUCKDB_SHUTDOWN_GRACE_SECONDS"] = "1"
    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer, running_worker(
            executable, CATALOG, directory, ("1", "native-resource-consumer", "fixture"), env) as (port, _):
        thread = threading.Thread(target=peer.serve_forever)
        thread.start()
        try:
            update = final_count_update(request(directory / "broadcast-http-fixture.parquet"), producer,
                                        f"http://127.0.0.1:{peer.server_port}{output}")
            def call(method, path, body=None):
                """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
                return fetch(port, method, path, body, headers)

            memory = {"name": "EXCEEDED_LOCAL_MEMORY_LIMIT", "code": 131079, "type": "INSUFFICIENT_RESOURCES"}
            spill = {"name": "EXCEEDED_SPILL_LIMIT", "code": 131078, "type": "INSUFFICIENT_RESOURCES"}
            overflow = {"name": "NUMERIC_VALUE_OUT_OF_RANGE", "code": 19, "type": "USER_ERROR"}
            remote_task = {"name": "REMOTE_TASK_ERROR", "code": 65542, "type": "INTERNAL_ERROR"}
            generic = {"name": "GENERIC_INTERNAL_ERROR", "code": 65536, "type": "INTERNAL_ERROR"}
            status = {"taskId": producer, "taskInstanceId": 17, "state": "FAILED"}
            cases = [
                ("memory", [17], [], status, memory, memory),
                ("spill", [17], [503, 429], status, spill, spill),
                ("negative-instance", [-17], [], {**status, "taskInstanceId": -17, "state": "FAILING"}, memory, memory),
                ("numeric-overflow", [17], [], status, overflow, overflow),
                ("remote-task", [17], [], status, remote_task, remote_task),
                ("other-instance", [17], [], {**status, "taskInstanceId": 18}, memory, generic),
                ("replaced-on-retry", [17, 18], [503], {**status, "taskInstanceId": 18}, memory, generic),
                ("other-task", [17], [], {**status, "taskId": "upstream.1.1.0"}, memory, generic),
                ("running", [17], [], {**status, "state": "RUNNING"}, memory, generic),
                ("wrong-code", [17], [], status, {**memory, "code": 131078}, generic),
                ("unknown", [17], [], status, {"name": "UNKNOWN_ERROR"}, generic),
                ("oversized", [17], [], {**status, "padding": "x" * (64 * 1024)}, memory, generic),
            ]
            mismatches = []
            for attempt, (label, instances, transient, reply, error, expected) in enumerate(cases):
                requests.clear()
                page_instances[:] = instances
                reply = {**reply, "failures": [{"errorCode": error, "message": "upstream-fixture-message"}]}
                status_replies[:] = [(code, b"") for code in transient] + [(200, json.dumps(reply).encode())]
                task = f"/v1/task/upstream.0.0.{attempt}"
                require(call("POST", task, update)[0] == 200, f"{label}: consumer rejected")
                deadline = time.monotonic() + 5
                while True:
                    code, page, body = call("GET", task + "/results/0/0")
                    require(code == 204 and not body and page["x-trino-page-end-sequence-id"] == "0",
                            f"{label}: producer failure exposed data or advanced the token")
                    if page["x-trino-task-failed"] == "true":
                        break
                    require(time.monotonic() < deadline, f"{label}: consumer did not reach terminal failure")
                info = json.loads(call("GET", task + "/status")[2])
                failure, = info["failures"]
                observed = failure.get("errorCode")
                expected_requests = [output + "/0", status_path] * (len(transient) + 1)
                if len(instances) > 1:
                    expected_requests.pop()
                if observed != expected or requests != expected_requests:
                    mismatches.append(label)
                print(f"{label}: {observed and observed['name']}, {len(requests)} upstream requests", flush=True)
                require(info["state"] == "FAILED" and info["memoryReservation"] == "0B",
                        f"{label}: consumer did not release its memory")
                if label == "remote-task":
                    require(failure["message"] == "upstream-fixture-message",
                            f"{label}: lost the first upstream failure reason")
                else:
                    require("upstream-fixture-message" not in failure["message"],
                            f"{label}: copied upstream message")
                call("DELETE", task)
            pool = json.loads(call("GET", "/v1/memory")[2])["pool"]
            require(pool["reservedBytes"] == 0 and not pool["taskMemoryReservations"], "Consumer left retained buffers")
            require(not mismatches, f"Upstream status or retry contract mismatch: {mismatches}")
        finally:
            peer.shutdown()
            thread.join()


def check_grouped_remote_inputs(executable, directory):
    """构造两路远端 PARTIAL 输入和多路 FINAL/Window 计划，验证迟到分支、producer 绑定、列重排、结果多重集和内存释放。"""
    document = request(directory / "broadcast-http-fixture.parquet")
    key = {"name": "id", "type": "bigint"}
    count = {"name": "count", "type": "bigint"}
    partial_count = {"name": "partial_count", "type": "bigint"}
    hash_partitioning = {
        "handle": {"connectorHandle": {"partitioning": "FIXED", "function": "HASH"}, "scaleWriters": False},
        "arguments": [{"expression": {"@type": "reference", **key}}],
    }

    for use_duckdb, use_window in ((False, False), (True, False), (True, True)):
        headers, env = fixture_auth()
        env["XDUCKDB_FINAL_AGGREGATION"] = str(use_duckdb).lower()
        env["XDUCKDB_SHUTDOWN_GRACE_SECONDS"] = "1"
        with running_worker(executable, CATALOG, directory, ("1", "native-union", "fixture"), env) as (port, _):
            def call(method, path, body=None):
                """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
                return fetch(port, method, path, body, headers)

            producers = [f"union_input.{stage}.0.0" for stage in (1, 2)]
            locations = [f"http://127.0.0.1:{port}/v1/task/{producer}/results/0" for producer in producers]
            branches = [final_count_update(document, producer, location)
                        for producer, location in zip(producers, locations)]
            ordered = [[key, partial_count], [partial_count, key]]
            sources = []
            inputs = []
            for stage, (branch, layout) in enumerate(zip(branches, ordered), 1):
                remote = copy.deepcopy(branch["fragment"]["root"]["source"])
                remote.update(id=str(stage), sourceFragmentIds=[str(stage)], outputs=layout)
                assignment = branch["splitAssignments"][0]
                assignment["planNodeId"] = assignment["splits"][0]["planNodeId"] = remote["id"]
                if stage == 2:
                    assigned_key = {"name": "branch_key", "type": "bigint"}
                    sources.append({"@type": "project", "source": remote, "assignments": {"assignments": {
                        "6|bigint|branch_key": {"@type": "reference", **key},
                        "6|bigint|partial_count": {"@type": "reference", **partial_count},
                    }}})
                    inputs.append([assigned_key, partial_count])
                else:
                    sources.append(remote)
                    inputs.append([key, partial_count])

                scan = copy.deepcopy(document)
                scan_node = scan["fragment"]["root"]
                scan_node["table"]["connectorHandle"]["partitionSpecJsons"] = {"0": '{"spec-id":0,"fields":[]}'}
                scan["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["specId"] = 0
                scan["fragment"]["outputPartitioningScheme"].update(
                    partitioning=hash_partitioning, outputLayout=layout, bucketToPartition=[0])
                final = branch["fragment"]["root"]
                aggregation = copy.deepcopy(final["aggregations"]["6|bigint|count"])
                aggregation["arguments"] = []
                scan["fragment"]["root"] = {
                    **final, "step": "PARTIAL", "source": scan_node,
                    "aggregations": {"6|bigint|partial_count": aggregation},
                }
                code, _, body = call("POST", f"/v1/task/{producers[stage - 1]}", scan)
                require(code == 200, f"Could not create UNION branch {stage}: {body!r}")

            consumer = copy.deepcopy(branches[0])
            consumer["fragment"]["outputPartitioningScheme"]["outputLayout"] = [count]
            consumer["fragment"]["root"]["source"] = {
                "@type": "exchange", "scope": "LOCAL", "type": "REPARTITION",
                "partitioningScheme": {"partitioning": hash_partitioning, "outputLayout": [key, partial_count],
                                       "replicateNullsAndAny": False},
                "sources": sources, "inputs": inputs,
            }
            if use_window:
                # 两路各给每个键一行。只保留分区中的第二行，可同时验证封口和列重排。
                exchange = consumer["fragment"]["root"]["source"]
                handle = copy.deepcopy(hash_partitioning["handle"])
                handle["connectorHandle"]["@type"] = "system:io.trino.sql.planner.SystemPartitioningHandle"
                exchange["partitioningScheme"]["partitioning"] = {**hash_partitioning, "handle": handle}
                rank = {"@type": "reference", "type": "bigint", "name": "row_number"}
                one = {"@type": "constant", "type": "bigint",
                       "valueAsBlock": base64.b64encode(struct.pack("<I10sIBq", 10, b"LONG_ARRAY", 1, 0, 1)).decode()}
                consumer["fragment"].update(partitioning=handle, root={
                    "@type": "filter", "predicate": {
                        "@type": "call", "function": {
                            "signature": {
                                "name": {"catalogName": "system", "schemaName": "builtin",
                                         "functionName": "$operator$less_than"},
                                "argumentTypes": ["bigint", "bigint"], "returnType": "boolean",
                            },
                            "catalogHandle": "system:normal:system", "functionKind": "SCALAR",
                            "functionId": "$operator$less_than<t:orderable>(t,t):boolean",
                        },
                        "arguments": [one, rank],
                    },
                    "source": {
                        "@type": "window", "source": exchange, "specification": {"partitionBy": [key]},
                        "prePartitionedInputs": [], "preSortedOrderPrefix": 0,
                        "windowFunctions": {"6|bigint|row_number": {
                            "resolvedFunction": {
                                "signature": {
                                    "name": {"catalogName": "system", "schemaName": "builtin", "functionName": "row_number"},
                                    "argumentTypes": [], "returnType": "bigint",
                                },
                                "catalogHandle": "system:normal:system", "functionKind": "WINDOW",
                                "functionId": "row_number():bigint",
                            },
                            "arguments": [], "ignoreNulls": False, "distinct": False,
                            "frame": {"type": "ROWS", "startType": "UNBOUNDED_PRECEDING",
                                      "endType": "UNBOUNDED_FOLLOWING", "exclusion": "NO_OTHERS"},
                        }},
                    },
                })
                consumer["fragment"]["outputPartitioningScheme"]["outputLayout"] = [key]
            path = "/v1/task/union_input.0.0.0"
            output = path + "/results/0"
            code, _, body = call("POST", path, consumer)
            require(code == 200, f"Multi-input Fragment failed to bind: {body!r}")
            deadline = time.monotonic() + 5
            while True:
                _, _, body = call("GET", f"/v1/task/{producers[0]}/status")
                if json.loads(body)["state"] == "FINISHED":
                    break
                require(time.monotonic() < deadline, f"First branch did not drain: {producers[0]}")
                time.sleep(0.02)
            code, page, payload = call("GET", output + "/0")
            require(code == 204 and not payload and page["x-trino-buffer-complete"] == "false",
                    "First branch completed the Fragment before the second assignment")

            late = copy.deepcopy(branches[1])
            late["fragment"] = None
            wrong_source = copy.deepcopy(late)
            exchange = wrong_source["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["exchangeInput"]
            exchange.update(taskId=producers[0], location=locations[0])
            require(call("POST", path, wrong_source)[0] == 400, "Fragment accepted a producer from the wrong branch")
            require(call("POST", path, late)[0] == 200, "Fragment rejected the valid late branch")
            deadline = time.monotonic() + 5
            rows, token = [], "0"
            while True:
                code, page, payload = call("GET", f"{output}/{token}")
                require(code in (200, 204) and page["x-trino-task-failed"] == "false",
                        "Fragment could not consume both branches")
                if code == 200:
                    rows.extend(rows_in_response(payload))
                    token = page["x-trino-page-end-sequence-id"]
                if code == 204 and page["x-trino-buffer-complete"] == "true":
                    break
                require(time.monotonic() < deadline, "FINAL did not reach EOS")
            expected = [0, 1, 2] if use_window else [2, 2, 2]
            require(sorted(rows) == expected, "Fragment did not remap the second branch channels")
            require(call("DELETE", output)[0] == 204, "FINAL output did not close")
            _, response, body = call("GET", path)
            require(json.loads(body)["taskStatus"]["state"] == "FINISHED" and
                    (response.get("x-xduckdb-final-aggregation") == "true") == (use_duckdb and not use_window),
                    "FINAL terminal state or DuckDB execution marker mismatch")
            pool = json.loads(call("GET", "/v1/memory")[2])["pool"]
            require(pool["reservedBytes"] == 0 and not pool["taskMemoryReservations"],
                    "Multi-input Fragment retained Exchange pages")
    print("Multi-input FINAL and Window checked late sources, producer binding, channel remapping and cleanup: PASS")


def check_exchange_retry(call, document):
    # 对同一个结果 token 注入暂时不可用，然后返回空输入的 EOS。
    """注入 408、429、5xx、204 等上游响应和并发等待，验证同一 token 的有界重试、退避、健康 producer 切换及请求大小合同。"""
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
        """带事件门控的上游 Peer，可延迟 503、空页和 Page，用于验证重试、释放和 token 语义。"""
        def send_empty(self, complete):
            """发送带指定完成标志和固定实例、序列头的 204 空 Page。"""
            self.send_response(204)
            self.send_header("X-Trino-Task-Instance-Id", "17")
            self.send_header("X-Trino-Page-Sequence-Id", "0")
            self.send_header("X-Trino-Page-End-Sequence-Id", "0")
            self.send_header("X-Trino-Buffer-Complete", "true" if complete else "false")
            self.send_header("X-Trino-Task-Failed", "false")
            self.end_headers()

        def do_GET(self):
            """处理 HTTP GET 请求，按当前测试场景返回固定响应、代理上游或模拟等待。"""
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
            """处理 HTTP DELETE 请求，模拟结果缓冲或任务删除合同。"""
            requests.append(("DELETE", self.path))
            self.send_response(204)
            self.end_headers()

        def log_message(self, *args):
            """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
            pass

    with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        thread = threading.Thread(target=peer.serve_forever)
        thread.start()
        try:
            update = final_count_update(document, producer, f"http://127.0.0.1:{peer.server_port}{output}")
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
                timing = task_timing(headers)
                require(timing["fetch_ns"] > 0 and timing["fetch_attempts"] == len(statuses),
                        f"Remote timing must account for each attempt: {timing}")
                require(timing["input_first_ns"] is None and timing["input_last_ns"] is None,
                        "Empty replies must not be reported as input pages")
                code, _, body = call("GET", task + "/exchange-timing")
                require(code == 200, "Terminal exchange timing is missing")
                exchange = json.loads(body)
                require(exchange["task_id"] == task.rsplit("/", 1)[1] and not exchange["inputs_truncated"],
                        "Exchange timing must identify the retained Task")
                edge, = exchange["inputs"]
                require(edge["producer"] == producer and edge["buffer"] == 0 and edge["first_request_ns"] >= 0,
                        "Exchange timing must identify the observed producer and buffer")
                require(edge["first_input_ns"] is None and edge["last_input_ns"] is None,
                        "An empty response must not be recorded as a nonempty page")
                require((edge["eos_ns"] is None) == expected_failed and exchange["first_output_ns"] is None,
                        "Only a successful stream close must record EOS, without publishing empty output")

            statuses[:] = [200]
            requests.clear()
            task = "/v1/task/retry.0.0.2"
            require(call("POST", task, update)[0] == 200, "Delayed Remote Task was rejected")
            require(waiting.wait(2), "The Task did not issue its Exchange GET")
            require(call("GET", task + "/exchange-timing")[0] == 409, "Running Task must not expose terminal timing")
            with ThreadPoolExecutor(max_workers=1) as client:
                try:
                    pending = client.submit(call, "DELETE", task + "?abort=false")
                    code, headers, body = pending.result(timeout=0.75)
                    require(code == 200 and json.loads(body)["taskStatus"]["state"] == "CANCELED",
                            "Cancellation must finish while an upstream GET is blocked")
                    canceled_timing = task_timing(headers)
                    require(canceled_timing["fetch_ns"] > 0 and canceled_timing["fetch_attempts"] == 1,
                            "Cancellation must preserve elapsed time for the in-flight fetch")
                    code, _, exchange_at_cancel = call("GET", task + "/exchange-timing")
                    require(code == 200 and json.loads(exchange_at_cancel)["inputs"][0]["eos_ns"] is None,
                            "Canceled fetch must not produce an EOS timestamp")
                finally:
                    release.set()
            require(sent.wait(2), "The peer did not release its delayed response")
            for _ in range(5):
                require(json.loads(call("GET", task + "/status")[2])["state"] == "CANCELED",
                        "A late Exchange response reopened a canceled Task")
                time.sleep(0.02)
            require(requests == [("GET", output + "/0")], "Cancellation scheduled an extra Exchange request")
            require(task_timing(call("GET", task)[1]) == canceled_timing,
                    "A late Exchange response changed the terminal Task timing")
            require(call("GET", task + "/exchange-timing")[2] == exchange_at_cancel,
                    "A late Exchange response changed the terminal exchange timing")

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
    """生成 60 秒有效的固定测试 JWT 和配套环境变量，仅用于回环 fixture；密钥是公开测试常量，不用于真实部署。"""
    secret = "xduckdb-test-fixture"
    key = hmac.digest(hmac.digest(bytes(32), secret.encode(), "sha256"), b"internal-communication\x01", "sha256")

    def b64(value):
        """用 URL-safe Base64 编码字节并去除等号填充。"""
        return base64.urlsafe_b64encode(value).rstrip(b"=")

    payload = json.dumps({"sub": "fixture", "exp": int(time.time()) + 60}).encode()
    message = b64(b'{"alg":"HS256"}') + b"." + b64(payload)
    headers = {"X-Trino-Internal-Bearer": (message + b"." + b64(hmac.digest(key, message, "sha256"))).decode()}
    return headers, {**os.environ, "XDUCKDB_TRINO_SHARED_SECRET": secret}


def check_readiness(executable, directory):
    """让注册依次经历拒绝、接受、拒绝和恢复，确认排空立即撤销就绪。"""
    accepted = threading.Event()
    rejected = threading.Event()

    class Coordinator(BaseHTTPRequestHandler):
        """只模拟控制面注册应答，不处理 Task。"""

        def log_message(self, *args):
            """关闭模拟注册服务的默认请求日志，避免在测试输出中记录内部请求。"""

        def do_POST(self):
            """仅接受带身份且指向注册路径的请求。"""
            self.rfile.read(int(self.headers["Content-Length"]))
            if self.path != "/v1/announce" or not self.headers.get("X-Trino-Internal-Bearer"):
                self.send_error(400)
                return
            if accepted.is_set():
                self.send_response(204)
            else:
                self.send_response(503)
                rejected.set()
            self.end_headers()

    _, env = fixture_auth()
    env.update(XDUCKDB_SHUTDOWN_GRACE_SECONDS="2", XDUCKDB_COORDINATOR_HOST="127.0.0.1",
               XDUCKDB_WORKER_HOST="127.0.0.1")
    with ThreadingHTTPServer(("127.0.0.1", 0), Coordinator) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            args = (str(server.server_port), "native-ready", "fixture")
            with running_worker(executable, CATALOG, directory, args, env) as (port, worker):
                def expect(status, state="ACTIVE"):
                    """按真实响应等待有界状态转换。"""
                    deadline = time.monotonic() + 10
                    while time.monotonic() < deadline:
                        code, headers, body = fetch(port, "GET", "/readyz")
                        info = json.loads(fetch(port, "GET", "/v1/info")[2])
                        if code == status and info["state"] == state:
                            require(not body and headers.get("cache-control") == "no-store",
                                    "Readiness response must be empty and uncached")
                            return
                        time.sleep(0.1)
                    raise RuntimeError(f"Expected readiness {status}/{state}, got {code}/{info['state']}")

                require(rejected.wait(5), "Missing first announcement")
                expect(503)
                require(fetch(port, "GET", "/readyz/other")[0] == 401, "Readiness bypassed authentication")
                require(fetch(port, "GET", "/v1/xduckdb/metrics")[0] == 401, "Metrics lost authentication")
                accepted.set()
                expect(200)
                accepted.clear()
                expect(503)
                accepted.set()
                expect(200)
                worker.terminate()
                expect(503, "SHUTTING_DOWN")
        finally:
            server.shutdown()
            thread.join()


def check_shutdown(executable, directory):
    """验证 SIGTERM 后 Worker 先进入 SHUTTING_DOWN、拒绝新 Task，并按 drain 开关完成既有 Task 或在宽限期后以退出码 1 结束。"""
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
                """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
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


def check_runner_shutdown(executable, directory):
    """通过生产 Runner 的 start_worker 生命周期验证 Worker 超过 7 秒 drain 预算后退出为 1，且 Runner 保留非 SIGKILL 的错误证据。"""
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "deploy/java-reference"))
    from verify_native_scan import start_worker

    headers, env = fixture_auth()
    env.update(XDUCKDB_SHUTDOWN_GRACE_SECONDS="1", XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS="7")
    args = SimpleNamespace(worker=executable, catalog_id=CATALOG, warehouse=directory,
                           coordinator_port=1, environment="fixture", worker_environment=env)
    pending = request(directory / "http-fixture.parquet")
    pending["splitAssignments"][0].update(splits=[], noMoreSplits=False)
    shutdown_error = None
    started = None
    try:
        with ExitStack() as stack:
            worker, port = start_worker(stack, args, "native-runner-shutdown")
            code, _, body = fetch(port, "POST", "/v1/task/runnershutdown.0.0.0", pending, headers)
            require(code == 200 and json.loads(body)["taskStatus"]["state"] == "RUNNING",
                    "Runner shutdown regression must start with an active Task")
            started = time.monotonic()
    except RuntimeError as error:
        if started is None:
            raise
        shutdown_error = str(error)
    elapsed = time.monotonic() - started
    print(json.dumps({"worker_exit": worker.returncode, "configured_drain_seconds": 7,
                      "elapsed_seconds": round(elapsed, 3), "runner_error": shutdown_error}), flush=True)
    require(worker.returncode != -signal.SIGKILL, "Runner killed a Worker before its drain timeout")
    require(worker.returncode == 1 and elapsed >= 6.8, "Worker did not report its own drain timeout")
    require(shutdown_error == "native-runner-shutdown exited with status 1; expected 0",
            "Runner did not report the unexpected Worker exit")


def check_delete_before_update(executable, directory):
    """验证 TaskUpdate 到达前 DELETE 的 ABORTED/CANCELED 语义、实例 ID、终态响应和后续重复请求保持同一 TaskInfo。"""
    headers, env = fixture_auth()
    env["XDUCKDB_MAX_ACTIVE_TASKS"] = "1"
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        document = request(directory / "http-fixture.parquet")
        for index, abort in enumerate((True, False)):
            task = f"/v1/task/earlydelete.0.{index}.0"
            if abort:
                code, pending, _ = fetch(port, "GET", task + "/results/0/0", headers=headers)
                require(code == 204 and pending["x-trino-buffer-complete"] == "false", "Missing initial Task identity")
            code, _, body = fetch(port, "DELETE", task + f"?abort={str(abort).lower()}", headers=headers)
            require(code == 200, f"DELETE before TaskUpdate returned {code}")
            info = json.loads(body)
            status = info["taskStatus"]
            require(status["state"] == ("ABORTED" if abort else "CANCELED") and status["memoryReservation"] == "0B"
                    and "firstStartTime" not in info["stats"] and "endTime" in info["stats"],
                    "Unregistered Task must enter its requested terminal state without executing")
            if abort:
                require(pending["x-trino-task-instance-id"] == str(status["taskInstanceId"]),
                        "Early deletion changed the already announced result instance")
            code, result, output = fetch(port, "GET", task + "/results/0/0", headers=headers)
            require(code == 204 and not output and result["x-trino-task-instance-id"] == str(status["taskInstanceId"])
                    and result["x-trino-task-failed"] == str(abort).lower()
                    and result["x-trino-buffer-complete"] == str(not abort).lower(),
                    "Early deletion produced an incompatible terminal buffer response")
            for method, path, payload in (("DELETE", task, None), ("GET", task, None), ("POST", task, document)):
                code, _, body = fetch(port, method, path, payload, headers)
                require(code == 200 and json.loads(body) == info, f"{method} reopened the preempted Task")
            code, _, body = fetch(port, "GET", task + "/status", headers=headers)
            require(code == 200 and json.loads(body) == status, "Status diverged from the retained TaskInfo")
        live = "/v1/task/earlydelete.0.2.0"
        require(fetch(port, "POST", live, document, headers)[0] == 200, "Early deletion consumed an active Task slot")
        code, _, body = fetch(port, "DELETE", live, headers=headers)
        require(code == 200 and json.loads(body)["taskStatus"]["state"] == "ABORTED",
                "Default DELETE must abort an active Task")


def check_early_buffer_close(executable, directory):
    """验证 TaskUpdate 前的单 Buffer DELETE 保留关闭意图，并在 Buffer 创建后以销毁终态发布。"""
    headers, env = fixture_auth()
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        task = "/v1/task/earlybufferclose.0.0.0"
        buffer_path = task + "/results/0"

        code, _, _ = fetch(port, "DELETE", buffer_path, headers=headers)
        require(code == 204, f"Early result buffer DELETE returned {code}")
        code, _, _ = fetch(port, "DELETE", buffer_path, headers=headers)
        require(code == 204, "Repeated early result buffer DELETE must remain idempotent")

        document = request(directory / "http-fixture.parquet")
        code, _, body = fetch(port, "POST", task, document, headers)
        require(code == 200, f"TaskUpdate after early buffer close returned {code}: {body!r}")

        code, result_headers, body = fetch(port, "GET", buffer_path + "/0", headers=headers)
        require(code == 204 and body == b"", "Destroyed buffer must not publish pre-close pages")
        require(result_headers["x-trino-buffer-complete"] == "true",
                "Early buffer close must survive TaskUpdate and report completion")

        code, _, _ = fetch(port, "DELETE", buffer_path, headers=headers)
        require(code == 204, "Destroyed buffer DELETE after TaskUpdate must return 204")

        code, _, body = fetch(port, "DELETE", task + "?abort=false", headers=headers)
        require(code == 200 and json.loads(body)["taskStatus"]["state"] == "CANCELED",
                "A consumer-abandoned buffer must not keep the Task alive")
    print("HTTP early result buffer close: PASS")


def check_early_partition_close(executable, directory):
    """验证 TaskUpdate 前关闭一个 HASH 分区时，该分区页被丢弃，另一分区仍可完整读取。"""
    headers, env = fixture_auth()
    document = request(directory / "http-fixture.parquet")
    key = {"name": "id", "type": "bigint"}
    fragment = document["fragment"]
    fragment["root"] = {
        "@type": "aggregation", "id": "18", "step": "PARTIAL",
        "aggregations": {}, "preGroupedSymbols": [],
        "groupingSets": {"groupingKeys": [key], "groupingSetCount": 1, "globalGroupingSets": []},
        "source": fragment["root"],
    }
    scheme = fragment["outputPartitioningScheme"]
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="HASH")
    scheme["partitioning"]["arguments"] = [{"expression": {"@type": "reference", **key}}]
    scheme["bucketToPartition"] = [0, 1]
    document["outputIds"]["buffers"]["1"] = 1

    def expected_partition(value):
        """按 Worker 的固定 HASH 合同复算行所属分区。"""
        mask = (1 << 64) - 1
        mixed = (value * 0xc2b2ae3d27d4eb4f) & mask
        raw = (((mixed << 31) | (mixed >> 33)) * 0x9e3779b185ebca87) & mask
        return ((raw ^ (raw >> 32)) & 0xffffffff) >> 31

    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        task = "/v1/task/earlypartitionclose.0.0.0"
        require(fetch(port, "DELETE", task + "/results/0", headers=headers)[0] == 204,
                "Early partition DELETE must be idempotent before TaskUpdate")
        require(fetch(port, "DELETE", task + "/results/0", headers=headers)[0] == 204,
                "Repeated early partition DELETE must remain idempotent")
        require(fetch(port, "POST", task, document, headers)[0] == 200, "HASH TaskUpdate was rejected")

        code, response_headers, body = fetch(port, "GET", task + "/results/0/0", headers=headers)
        require(code == 204 and body == b"", "Closed partition must not publish pages")
        require(response_headers["x-trino-buffer-complete"] == "true",
                "Closed partition must report completion immediately")

        expected = {value for value in range(ROWS) if value != 1 and expected_partition(value) == 1}
        token = 0
        for _ in range(500):
            code, response_headers, payload = fetch(
                port, "GET", task + f"/results/1/{token}", headers=headers)
            require(code in (200, 204) and response_headers["x-trino-task-failed"] == "false",
                    "Closing one partition failed the remaining partition")
            if code == 200:
                for value in rows_in_response(payload):
                    require(value in expected, "Remaining partition returned an unexpected row")
                    expected.remove(value)
                token = int(response_headers["x-trino-page-end-sequence-id"])
            if response_headers["x-trino-buffer-complete"] == "true":
                break
        else:
            raise RuntimeError("Remaining partition never reached EOS")
        require(not expected, "Early partition close changed or lost rows in the remaining partition")
        require(fetch(port, "DELETE", task + "/results/1", headers=headers)[0] == 204,
                "Remaining partition cleanup failed")
        state = json.loads(fetch(port, "GET", task + "/status", headers=headers)[2])["state"]
        require(state == "FINISHED", f"Both output partitions must converge to FINISHED, got {state}")
    print("HTTP early partition close: PASS")


def check_early_buffer_close_retry(executable, directory):
    """验证永久批次拒绝不会消费早到关闭意图，后续合法 TaskUpdate 仍销毁 Buffer。"""
    headers, env = fixture_auth()
    env["XDUCKDB_MAX_PENDING_SPLITS_PER_TASK"] = "1"
    env["XDUCKDB_MAX_TRACKED_SPLITS_PER_TASK"] = "1"
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        task = "/v1/task/earlycloseretry.0.0.0"
        buffer_path = task + "/results/0"
        require(fetch(port, "DELETE", buffer_path, headers=headers)[0] == 204,
                "Early close must be accepted before the first TaskUpdate")

        document = request(directory / "http-fixture.parquet")
        overflow = copy.deepcopy(document)
        splits = overflow["splitAssignments"][0]["splits"]
        second_split = copy.deepcopy(splits[0])
        second_split["sequenceId"] = 2
        splits.append(second_split)
        code, response_headers, body = fetch(port, "POST", task, overflow, headers)
        require(code == 413 and response_headers.get("x-xduckdb-unavailable-reason") == "split_queue_batch_too_large",
                f"Oversized first TaskUpdate must be rejected with 413, got {code}: {body!r}")
        require(fetch(port, "POST", task, document, headers)[0] == 200,
                "A valid smaller update must admit the Task after batch rejection")

        code, result_headers, payload = fetch(port, "GET", buffer_path + "/0", headers=headers)
        require(code == 204 and payload == b"", "Retried TaskUpdate must preserve the early close")
        require(result_headers["x-trino-buffer-complete"] == "true",
                "Early close must survive a rejected oversized batch")
        code, _, body = fetch(port, "DELETE", task + "?abort=false", headers=headers)
        require(code == 200 and json.loads(body)["taskStatus"]["state"] == "CANCELED",
                "Closed single buffer must converge the retried Task to CANCELED")
    print("HTTP early buffer close retry: PASS")


def check_early_broadcast_close(executable, directory):
    """验证 TaskUpdate 前关闭一个广播消费者时，其他消费者仍能读到共享页并正常封口。"""
    headers, env = fixture_auth()
    document = request(directory / "http-fixture.parquet")
    handle = document["fragment"]["outputPartitioningScheme"]["partitioning"]["handle"]["connectorHandle"]
    handle.update(partitioning="FIXED", function="BROADCAST")
    document["outputIds"].update(type="BROADCAST", noMoreBufferIds=True,
                                 buffers={"0": 0, "1": 0})
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        task = "/v1/task/earlybroadcastclose.0.0.0"
        require(fetch(port, "DELETE", task + "/results/0", headers=headers)[0] == 204,
                "Early broadcast consumer DELETE must be retained")
        require(fetch(port, "POST", task, document, headers)[0] == 200, "BROADCAST TaskUpdate was rejected")

        code, response_headers, body = fetch(port, "GET", task + "/results/0/0", headers=headers)
        require(code == 204 and body == b"" and response_headers["x-trino-buffer-complete"] == "true",
                "Pre-closed broadcast consumer must complete without pages")

        token = 0
        rows = []
        read_headers = {**headers, "X-Trino-Max-Size": "1048576B"}
        for _ in range(500):
            code, response_headers, payload = fetch(
                port, "GET", task + f"/results/1/{token}", headers=read_headers)
            require(code in (200, 204) and response_headers["x-trino-task-failed"] == "false",
                    "Remaining broadcast consumer failed after an early close")
            if code == 200:
                rows.extend(rows_in_response(payload))
                token = int(response_headers["x-trino-page-end-sequence-id"])
            if response_headers["x-trino-buffer-complete"] == "true":
                break
        else:
            raise RuntimeError("Remaining broadcast consumer never reached EOS")
        require(len(rows) == ROWS and rows.count(None) == 1,
                "Early broadcast close changed the shared page set for the other consumer")
        require(fetch(port, "DELETE", task + "/results/1", headers=headers)[0] == 204,
                "Remaining broadcast consumer cleanup failed")
        state = json.loads(fetch(port, "GET", task + "/status", headers=headers)[2])["state"]
        require(state == "FINISHED", f"Broadcast Task must finish after all consumers close, got {state}")
    print("HTTP early broadcast close: PASS")


def check_early_arbitrary_close(executable, directory):
    """验证 TaskUpdate 前关闭 ROUND_ROBIN 消费者时，延迟分发页不会写入已销毁分区。"""
    headers, env = fixture_auth()
    document = request(directory / "hash-http-fixture.parquet")
    scheme = document["fragment"]["outputPartitioningScheme"]
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="ROUND_ROBIN")
    scheme["bucketToPartition"] = [0, 1]
    document["outputIds"].update(type="ARBITRARY", buffers={"0": 0, "1": 1})
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        task = "/v1/task/earlyarbitraryclose.0.0.0"
        require(fetch(port, "DELETE", task + "/results/0", headers=headers)[0] == 204,
                "Early ARBITRARY consumer DELETE must be retained")
        require(fetch(port, "POST", task, document, headers)[0] == 200, "ARBITRARY TaskUpdate was rejected")

        code, response_headers, body = fetch(port, "GET", task + "/results/0/0", headers=headers)
        require(code == 204 and body == b"" and response_headers["x-trino-buffer-complete"] == "true",
                "Pre-closed ARBITRARY consumer must complete immediately")

        token = 0
        rows = []
        read_headers = {**headers, "X-Trino-Max-Size": "1048576B"}
        for _ in range(500):
            code, response_headers, payload = fetch(
                port, "GET", task + f"/results/1/{token}", headers=read_headers)
            require(code in (200, 204) and response_headers["x-trino-task-failed"] == "false",
                    "Remaining ARBITRARY consumer failed after early close")
            if code == 200:
                rows.extend(rows_in_response(payload))
                token = int(response_headers["x-trino-page-end-sequence-id"])
            if response_headers["x-trino-buffer-complete"] == "true":
                break
        else:
            raise RuntimeError("Remaining ARBITRARY consumer never reached EOS")
        require(rows == list(range(170000)), "Early ARBITRARY close changed row ownership")
        require(fetch(port, "DELETE", task + "/results/1", headers=headers)[0] == 204,
                "Remaining ARBITRARY consumer cleanup failed")
        state = json.loads(fetch(port, "GET", task + "/status", headers=headers)[2])["state"]
        require(state == "FINISHED", f"ARBITRARY Task must finish after consumers close, got {state}")
    print("HTTP early arbitrary close: PASS")


def check_concurrent_tasks(executable, directory):
    """在同一 Worker 上交错重试、慢速输出、终态记录和活动 Task 准入，验证槽位、503、输出身份、计时字段和内存回收。"""
    headers, env = fixture_auth()
    env["XDUCKDB_FINAL_AGGREGATION"] = "true"
    env["XDUCKDB_EXCHANGE_REQUEST_BYTES"] = "262144"
    with running_worker(executable, CATALOG, directory, ("1", "native-test", "fixture"), env) as (port, _):
        slow = "/v1/task/synthetic.0.0.0"
        fast = "/v1/task/synthetic.0.1.0"
        document = request(directory / "http-fixture.parquet")

        def call(method, path, body=None):
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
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
        _, result_headers, body = call("DELETE", slow + "?abort=false")
        require(json.loads(body)["taskStatus"]["state"] == "CANCELED", "Slow Task did not cancel")
        timing = task_timing(result_headers)
        require(timing["scan_ns"] > 0 and timing["partition_encode_ns"] > 0 and timing["output_blocked_ns"] > 0,
                f"Full output buffer did not preserve scan, encoding and backpressure times: {timing}")
        canceled_info = json.loads(call("GET", slow)[2])["stats"]
        require(canceled_info["outputBlockedTime"] != "0s" and canceled_info["totalBlockedTime"] != "0s",
                "TaskStats must expose the measured output backpressure duration")
        require(canceled_info["outputBlockedTime"] == canceled_info["totalBlockedTime"],
                "The current native Task has one measured blocked-time owner")
        require(timing["fetch_attempts"] == 0 and timing["fetch_ns"] == 0, "Scan Task must not report remote fetches")
        status = json.loads(call("POST", fast, empty)[2])["taskStatus"]
        require(status["taskInstanceId"] == instance and status["state"] == "FINISHED", "Retry replaced terminal Task identity")

        for index in range(144):
            path = f"/v1/task/retired.0.{index}.0"
            require(call("POST", path, empty)[0] == 200, "Recent terminal records blocked admission")
            require(json.loads(call("DELETE", path + "?abort=false")[2])["taskStatus"]["state"] == "CANCELED",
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


def check_partial_limit(executable, directory):
    """构造带冲突下推限制和迟到 split 的 PARTIAL LIMIT，验证只输出前缀、拒绝矛盾计划、保留可重放页并在 EOS 后跳过未读 split。"""
    headers, env = fixture_auth()
    document = request(directory / "broadcast-http-fixture.parquet")
    fragment = document["fragment"]
    fragment["partitioning"] = {"scaleWriters": False, "connectorHandle": {
        "partitioning": "SOURCE", "function": "UNKNOWN",
    }}
    scan = fragment["root"]
    scan["table"]["connectorHandle"]["limit"] = 2
    fragment["root"] = {"@type": "limit", "id": "18", "source": scan, "count": 2,
                        "partial": True, "tiesResolvingScheme": None, "preSortedInputs": []}
    assignment = document["splitAssignments"][0]
    assignment["noMoreSplits"] = False
    assignment["splits"][0]["split"]["connectorSplit"]["splitWeight"] = 150
    unread = copy.deepcopy(assignment["splits"][0])
    unread["sequenceId"] = 2
    unread["split"]["connectorSplit"]["path"] = str(directory / "unread.parquet")
    unread["split"]["connectorSplit"]["splitWeight"] = 250
    assignment["splits"].append(unread)
    invalid_weight = copy.deepcopy(document)
    invalid_weight["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["splitWeight"] = 0

    with running_worker(executable, CATALOG, directory, ("1", "native-limit", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
            return fetch(port, method, path, body, headers)

        task = "/v1/task/plain_limit.1.0.0"
        output = task + "/results/0"
        code, _, body = call("POST", "/v1/task/weight_invalid.1.0.0", invalid_weight)
        require(code == 400, f"Non-positive splitWeight was accepted: {code} {body}")
        for field, value in (("count", -1), ("preSortedInputs", [{"name": "id", "type": "bigint"}])):
            unsupported = copy.deepcopy(document)
            unsupported["fragment"]["root"][field] = value
            require(call("POST", task, unsupported)[0] == 400, f"Invalid LIMIT {field} was accepted")
        mismatch = copy.deepcopy(document)
        mismatch["fragment"]["root"]["source"]["table"]["connectorHandle"]["limit"] = 1
        require(call("POST", task, mismatch)[0] == 400, "Conflicting Iceberg LIMIT was accepted")
        code, _, body = call("POST", task, document)
        require(code == 200, f"Valid LIMIT was rejected: {body}")
        created = json.loads(body)["taskStatus"]
        # 两个 split 已进入原生调度队列，但 LIMIT 在首个 split 产出两行后立即结束，
        # 因此状态必须反映真实待执行数量，而不是继续输出全零占位值。
        require(created["queuedPartitionedDrivers"] == 2,
                f"Initial LIMIT Task status lost queued split count: {created}")
        require(created["queuedPartitionedSplitsWeight"] == 400,
                f"Initial LIMIT Task status lost custom split weight: {created}")
        code, page, payload = call("GET", output + "/0")
        require(code == 200 and list(rows_in_response(payload)) == [0, 1],
                "LIMIT did not retain exactly the requested prefix")
        end = page["x-trino-page-end-sequence-id"]
        late = copy.deepcopy(document)
        late["fragment"] = None
        late_assignment = late["splitAssignments"][0]
        late_assignment["noMoreSplits"] = True
        late_assignment["splits"] = [{**unread, "sequenceId": 3}]
        require(call("POST", task, late)[0] == 200, "Late split update after LIMIT was rejected")
        require(call("GET", output + "/0")[2] == payload, "Late update invalidated the unacknowledged LIMIT result")
        code, eos, _ = call("GET", f"{output}/{end}")
        require(code == 204 and eos["x-trino-buffer-complete"] == "true" and eos["x-trino-task-failed"] == "false",
                "LIMIT must reach EOS without opening queued or late splits")
        require(call("DELETE", output)[0] == 204, "LIMIT output did not close")
        code, _, body = call("GET", task)
        info = json.loads(body)
        status = info["taskStatus"]
        require(code == 200 and status["taskInstanceId"] == created["taskInstanceId"] and
                status["state"] == "FINISHED" and info["stats"]["outputPositions"] == 2,
                "LIMIT did not keep its output count and instance through draining")
        require(status["queuedPartitionedDrivers"] == 0 and status["runningPartitionedDrivers"] == 0 and
                status["queuedPartitionedSplitsWeight"] == 0 and
                status["runningPartitionedSplitsWeight"] == 0,
                "Terminal LIMIT Task must clear scheduler split feedback")
        pool = json.loads(call("GET", "/v1/memory")[2])["pool"]
        require(pool["reservedBytes"] == 0 and not pool["queryMemoryReservations"] and
                not pool["taskMemoryReservations"], "LIMIT retained Exchange pages after completion")
        print("LIMIT skipped queued and late splits, retained replayable output, and returned reservations: PASS")


def check_node_plan_rejection(executable, directory):
    """提交节点模式不支持的 Window 计划，验证 Worker 将其登记为稳定的 REMOTE_TASK_ERROR Task 失败，而不是进程崩溃或返回空结果。"""
    headers, env = fixture_auth()
    document = request(directory / "http-fixture.parquet")
    key = {"name": "id", "type": "bigint"}
    partition = {
        "handle": {"connectorHandle": {
            "@type": "system:io.trino.sql.planner.SystemPartitioningHandle",
            "partitioning": "FIXED", "function": "HASH",
        }, "scaleWriters": False},
        "arguments": [{"expression": {"@type": "reference", **key}}],
    }
    window = {
        "@type": "window",
        "source": {
            "@type": "exchange", "scope": "LOCAL", "type": "REPARTITION",
            "partitioningScheme": {"partitioning": partition, "outputLayout": [key],
                                   "replicateNullsAndAny": False},
            "sources": [{
                "@type": "remoteSource", "id": "17", "sourceFragmentIds": ["1"],
                "outputs": [key], "retryPolicy": "NONE", "exchangeType": "REPARTITION",
            }],
            "inputs": [[{"@type": "reference", **key}]],
        },
        "specification": {"partitionBy": [key]},
        "prePartitionedInputs": [],
        "preSortedOrderPrefix": 0,
        "windowFunctions": {"6|bigint|lag_id": {
            "resolvedFunction": {
                "signature": {
                    "name": {"catalogName": "system", "schemaName": "builtin", "functionName": "lag"},
                    "argumentTypes": ["bigint"], "returnType": "bigint",
                },
                "catalogHandle": "system:normal:system",
                "functionKind": "WINDOW",
                "functionId": "lag<t>(t):bigint",
            },
            "arguments": [{"@type": "reference", **key}],
            "ignoreNulls": False,
            "distinct": False,
            "frame": {"type": "ROWS", "startType": "UNBOUNDED_PRECEDING",
                      "endType": "CURRENT_ROW", "exclusion": "NO_OTHERS"},
        }},
    }
    rejection = copy.deepcopy(document)
    rejection["fragment"]["root"] = window
    rejection["fragment"]["partitionedSources"] = []
    rejection["fragment"]["partitioning"] = {
        "scaleWriters": False,
        "connectorHandle": {
            "@type": "system:io.trino.sql.planner.SystemPartitioningHandle",
            "partitioning": "FIXED", "function": "HASH",
        },
    }
    task = "/v1/task/window_rejection.0.0.0"
    with running_worker(executable, CATALOG, directory, ("1", "native-window-rejection", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
            return fetch(port, method, path, body, headers)

        code, _, body = call("POST", task, rejection)
        require(code == 200, f"Node-mode plan rejection must be registered as a failed Task: {body!r}")
        status = json.loads(body)["taskStatus"]
        require(status["state"] == "FAILED", f"Plan rejection state was {status['state']}")
        require(len(status["failures"]) == 1, "Plan rejection must publish one failure")
        failure = status["failures"][0]
        require(failure["errorCode"]["code"] == 65542 and
                failure["errorCode"]["name"] == "REMOTE_TASK_ERROR" and
                failure["errorCode"]["type"] == "INTERNAL_ERROR",
                f"Plan rejection error code mismatch: {failure.get('errorCode')}")
        require("Unsupported Trino window function or frame" == failure["message"],
                f"Plan rejection lost its binding reason: {failure['message']}")
        for _ in range(5):
            code, _, body = call("GET", task + "/status")
            require(code == 200, "Rejected Task status was unavailable")
            repeated = json.loads(body)
            require(repeated["state"] == "FAILED" and
                    repeated["failures"][0]["errorCode"]["name"] == "REMOTE_TASK_ERROR",
                    "Rejected Task status drifted between polls")
            time.sleep(0.02)
        code, headers, _ = call("GET", task + "/results/0/0")
        require(code == 204 and headers["x-trino-task-failed"] == "true",
                "Rejected Task result endpoint must report failed terminal state")
        print("Node-mode unsupported Window is a stable REMOTE_TASK_ERROR Task failure: PASS")


def check_node_request_burst(executable, directory):
    """占满 HTTP 读线程后突发节点查询，核对高并发配置的排队能力和默认配置的拒绝计数。"""
    for limit, readers_count, expect_rejection in ((48, 24, False), (16, 8, True), (96, 32, False)):
        headers, env = fixture_auth()
        env.update(XDUCKDB_MAX_ACTIVE_TASKS=str(limit), XDUCKDB_SHUTDOWN_GRACE_SECONDS="1")
        with running_worker(executable, CATALOG, directory, ("1", "native-burst", "fixture"), env) as (port, _):
            address = ("127.0.0.1", port)
            with ExitStack() as requests:
                clients = []
                # 按各档 HTTP 线程上限占满读头阶段，再检查队列容量和拒绝计数。
                with ExitStack() as readers:
                    for _ in range(readers_count):
                        reader = readers.enter_context(socket.create_connection(address, timeout=3))
                        reader.sendall(b"GET /v1/info HTTP/1.1\r\n")
                    for _ in range(48):
                        client = requests.enter_context(socket.create_connection(address, timeout=3))
                        clients.append(client)
                        client.sendall(b"GET /v1/info HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")
                    # 工作线程尚未释放时，已可读的连接说明入口提前断开了请求。
                    ready, _, _ = select.select(clients, [], [], 0.5)
                    require(bool(ready) == expect_rejection, f"Unexpected early responses at limit {limit}: {len(ready)}")
                dropped = 0
                for client in clients:
                    try:
                        with http.client.HTTPResponse(client) as response:
                            response.begin()
                            require(response.status == 200 and json.loads(response.read())["state"] == "ACTIVE",
                                    "Node status was not available after the burst")
                    except (http.client.RemoteDisconnected, ConnectionResetError):
                        dropped += 1
                require((dropped > 0) == expect_rejection, f"Unexpected dropped node requests: {dropped}")
            code, _, body = fetch(port, "GET", "/v1/xduckdb/metrics", headers=headers)
            require(code == 200 and json.loads(body)["http_queue_rejections"] == dropped,
                    "HTTP queue rejections did not match dropped connections")


def check_admission_and_long_poll(executable, directory):
    """用 8 个并发状态/结果轮询验证长轮询共享等待预算，并检查 metrics 鉴权、活动 Task 上限 503 和取消后槽位释放。"""
    headers, env = fixture_auth()
    env["XDUCKDB_MAX_ACTIVE_TASKS"] = "1"
    waiting = request(directory / "http-fixture.parquet")
    waiting["splitAssignments"][0].update(splits=[], noMoreSplits=False)
    active = "/v1/task/admission.0.0.0"
    queued = "/v1/task/admission.0.1.0"
    # 高并发池不能让多个空分区连续占用取页线程。重复拉取必须保留原 token。
    with running_worker(executable, CATALOG, directory, ("1", "native-poll", "fixture"),
                        {**env, "XDUCKDB_MAX_ACTIVE_TASKS": "96"}) as (port, _):
        require(fetch(port, "POST", active, waiting, headers)[0] == 200, "Could not start poll fixture")
        began = time.monotonic()
        for _ in range(3):
            status, result, _ = fetch(port, "GET", active + "/results/0/0", headers=headers)
            require(status == 204 and result["x-trino-page-end-sequence-id"] == "0" and
                    result["x-trino-buffer-complete"] == "false", "Empty poll advanced its token")
        require(time.monotonic() - began < 0.4, "Empty partitions monopolized the fetch pool")
        require(fetch(port, "DELETE", active, headers=headers)[0] == 200, "Could not cancel poll fixture")

    with running_worker(executable, CATALOG, directory, ("1", "native-admission", "fixture"), env) as (port, _):
        def call(method, path, payload=None, extra=None):
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
            return fetch(port, method, path, payload, {**headers, **(extra or {})})

        require(call("POST", active, waiting)[0] == 200, "First Task was not admitted")
        clients = 8
        start = threading.Barrier(clients)

        def poll(index):
            """并发执行一次状态或空结果轮询并返回耗时，用于验证共享等待预算。"""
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


def check_control_lease_expiry(executable, directory):
    """验证 Coordinator 控制面租约边界：控制面心跳续租，结果数据面请求不续租。"""
    headers, env = fixture_auth()
    env["XDUCKDB_TASK_CONTROL_LEASE_TIMEOUT_SECONDS"] = "1"
    task = "/v1/task/lease.0.0.0"
    pending = request(directory / "http-fixture.parquet")
    pending["splitAssignments"][0].update(splits=[], noMoreSplits=False)
    with running_worker(executable, CATALOG, directory, ("1", "native-lease", "fixture"), env) as (port, _):
        def call(method, path, payload=None):
            """通过受信 fixture JWT 调用节点模式 Task 控制面。"""
            return fetch(port, method, path, payload, headers)

        require(call("POST", task, pending)[0] == 200, "Lease Task was not admitted")
        # 不能轮询 TaskStatus，因为该控制面请求本身会续租。只读取不绑定具体 Task 的指标，
        # 等生命周期线程完成回收后再读取终态和错误码。
        deadline = time.monotonic() + 5
        abandoned = 0
        while time.monotonic() < deadline:
            metrics_code, _, metrics_body = call("GET", "/v1/xduckdb/metrics")
            require(metrics_code == 200, "Lease metrics endpoint was unavailable")
            abandoned = json.loads(metrics_body)["task_lifecycle"]["abandoned_tasks"]
            if abandoned >= 1:
                break
            time.sleep(0.05)
        else:
            raise RuntimeError("Abandoned Task did not reach FAILED before the test deadline")
        status_code, _, body = call("GET", task + "/status")
        require(status_code == 200, "Abandoned Task status was unavailable")
        status = json.loads(body)
        failure, = status["failures"]
        require(failure["errorCode"]["code"] == 65553 and
                failure["errorCode"]["name"] == "ABANDONED_TASK" and
                failure["errorCode"]["type"] == "INTERNAL_ERROR",
                f"Lease expiry did not preserve Trino ABANDONED_TASK: {failure}")
        require(call("GET", task + "/results/0/0")[1]["x-trino-task-failed"] == "true",
                "Abandoned Task result endpoint must publish failure headers")

        data_plane = "/v1/task/leasedata.0.0.0"
        require(call("POST", data_plane, pending)[0] == 200, "Data-plane lease Task was not admitted")
        metrics_code, _, metrics_body = call("GET", "/v1/xduckdb/metrics")
        require(metrics_code == 200, "Lease metrics endpoint was unavailable")
        data_plane_baseline = json.loads(metrics_body)["task_lifecycle"]["abandoned_tasks"]
        data_plane_requests = 0
        data_plane_deadline = time.monotonic() + 5
        data_plane_abandoned = data_plane_baseline
        while time.monotonic() < data_plane_deadline:
            result_code, result_headers, _ = call("GET", data_plane + "/results/0/0")
            data_plane_requests += 1
            require(result_code == 204, "Empty result-plane poll must remain a 204 response")
            if data_plane_requests == 1:
                require(result_headers["x-trino-task-failed"] == "false",
                        "Fresh data-plane lease Task must start in a live state")

            ack_code, _, _ = call("GET", data_plane + "/results/0/0/acknowledge")
            data_plane_requests += 1
            require(ack_code == 200, "Result ACK must remain available while the Task is registered")

            metrics_code, _, metrics_body = call("GET", "/v1/xduckdb/metrics")
            require(metrics_code == 200, "Lease metrics endpoint was unavailable")
            data_plane_abandoned = json.loads(metrics_body)["task_lifecycle"]["abandoned_tasks"]
            if data_plane_abandoned > data_plane_baseline:
                break
            time.sleep(0.1)
        else:
            raise RuntimeError("Data-plane activity renewed the control lease beyond the deadline")
        require(data_plane_requests >= 6,
                f"Data-plane lease check did not issue enough requests: {data_plane_requests}")
        data_status_code, _, data_body = call("GET", data_plane + "/status")
        require(data_status_code == 200, "Abandoned data-plane Task status was unavailable")
        data_status = json.loads(data_body)
        data_failure, = data_status["failures"]
        require(data_failure["errorCode"]["code"] == 65553 and
                data_failure["errorCode"]["name"] == "ABANDONED_TASK" and
                data_failure["errorCode"]["type"] == "INTERNAL_ERROR",
                f"Result-plane activity must not renew the control lease: {data_failure}")
        require(call("GET", data_plane + "/results/0/0")[1]["x-trino-task-failed"] == "true",
                "Abandoned data-plane Task result endpoint must publish failure headers")

        kept = "/v1/task/leasekeep.0.0.0"
        require(call("POST", kept, pending)[0] == 200, "Heartbeat Task was not admitted")
        # 轮询间隔必须明显小于 1 秒租约。第一次 GET 即续租，后续持续轮询跨越多个租约周期。
        heartbeat_deadline = time.monotonic() + 2.8
        while time.monotonic() < heartbeat_deadline:
            time.sleep(0.2)
            code, _, kept_body = call("GET", kept + "/status")
            require(code == 200 and json.loads(kept_body)["state"] == "RUNNING",
                    "Periodic Coordinator status poll renewed the lease incorrectly")
        require(call("DELETE", kept)[0] == 200, "Heartbeat Task cleanup failed")
    print("Coordinator control lease expiry and heartbeat renewal: PASS")


def check_slow_scan_http_progress(executable, directory, httpfs):
    """让一个真实 Parquet 读取停在 S3，再验证无关 Task 和节点控制请求可用。"""
    storage_started = threading.Event()
    release_storage = threading.Event()
    file = directory / "http-fixture.parquet"
    payload = file.read_bytes()

    class Storage(BaseHTTPRequestHandler):
        """可暂停的 HTTP 对象存储替身，支持 HEAD、Range GET 和可控释放。"""
        def do_HEAD(self):
            """处理 HTTP HEAD 请求，返回测试所需的元信息而不发送响应体。"""
            storage_started.set()
            if release_storage.wait(10):
                self.send_response(200)
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
            else:
                self.send_error(503)

        def do_GET(self):
            """处理 HTTP GET 请求，按当前测试场景返回固定响应、代理上游或模拟等待。"""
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
            """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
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
                    """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
                    return fetch(port, method, path, body, {**headers, **(extra or {})})

                require(call("POST", independent, waiting)[0] == 200, "Independent Task was not admitted")
                code, _, initial = call("POST", slow, document)
                require(code == 200, "Slow scan Task was not admitted")
                initial = json.loads(initial)["taskStatus"]
                require(storage_started.wait(5), "Slow scan did not reach the object store")

                requests = [slow + "/results/0/0"] * 4
                ready = threading.Barrier(len(requests) + 1)

                def send(path):
                    """在并发栅栏后发起一次结果 GET，并返回 HTTP 状态码。"""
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
    """验证 HASH 多输出分区的声明、缓冲映射不可替换、单分区关闭不终结整 Task，以及另一分区行集合精确匹配哈希合同。"""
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
        """按 Worker 的 hash 函数复算值所属固定分区，用于校验行落点。"""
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


def check_hash_output_capacity(executable, directory):
    """验证 HASH 输出按配置容量背压、HTTP Max-Size 分页、token 幂等重放、ACK 只计一次和分区 exchange timing 一致性。"""
    headers, env = fixture_auth()
    file = directory / "http-fixture.parquet"
    document = request(file)
    key = {"type": "bigint", "name": "id"}
    scheme = document["fragment"]["outputPartitioningScheme"]
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="HASH")
    scheme["partitioning"]["arguments"] = [{"expression": {"@type": "reference", **key}}]
    scheme["bucketToPartition"] = [0, 1]
    document["outputIds"]["buffers"]["1"] = 1
    path = "/v1/task/hash_output.0.0.0"
    for limit in (1048576, 4194304):
        with running_worker(executable, CATALOG, directory, ("1", "native-hash", "fixture"),
                            dict(env, XDUCKDB_HASH_OUTPUT_BUFFER_BYTES=str(limit))) as (port, _):
            require(fetch(port, "POST", path, document, headers)[0] == 200, "Could not admit HASH Task")
            deadline = time.monotonic() + 5
            while True:
                code, _, body = fetch(port, "GET", path, headers=headers)
                require(code == 200, "Could not read HASH TaskInfo")
                info = json.loads(body)
                if info["taskStatus"]["outputBufferStatus"]["overutilized"]:
                    break
                require(info["taskStatus"]["state"] == "RUNNING" and time.monotonic() < deadline,
                        "Unconsumed HASH output did not block")
                time.sleep(0.01)
            size = info["outputBuffers"]["totalBufferedBytes"]
            require(limit - 1048576 <= size <= limit and size > 0,
                    f"HASH Task output capacity {size} differs from configured {limit}")
            response_headers = {**headers, "X-Trino-Max-Size": "1048576B"}
            code, _, body = fetch(port, "GET", path + "/results/0/0", headers=response_headers)
            require(code == 200 and 16 < len(body) <= 1048576 + 16,
                    "Growing the output queue changed the HTTP response limit")
            page_headers = {**headers, "X-Trino-Max-Size": "1B"}
            code, fields, first = fetch(port, "GET", path + "/results/0/0", headers=page_headers)
            require(code == 200 and int(fields["x-trino-page-end-sequence-id"]) == 1,
                    "Expected a single first page")
            require(fetch(port, "GET", path + "/results/0/0", headers=page_headers)[2] == first,
                    "Reading the same token changed the first page")
            code, fields, second = fetch(port, "GET", path + "/results/0/1", headers=page_headers)
            require(code == 200 and int(fields["x-trino-page-end-sequence-id"]) == 2,
                    "Advancing the read did not acknowledge the first page")
            for _ in range(2):
                require(fetch(port, "GET", path + "/results/0/2/acknowledge", headers=headers)[0] == 200,
                        "Explicit acknowledgement failed")
            require(fetch(port, "DELETE", path, headers=headers)[0] == 200, "Could not cancel HASH Task")
            require(fetch(port, "GET", path + "/exchange-timing")[0] == 401,
                    "Exchange timing must require internal authentication")
            code, _, body = fetch(port, "GET", path + "/exchange-timing", headers=headers)
            require(code == 200, "HASH producer must expose terminal exchange timing")
            timing = json.loads(body)
            partitions = timing["partition_first_output_ns"]
            require(len(partitions) == 2 and all(type(value) is int and value >= 0 for value in partitions) and
                    min(partitions) == timing["first_output_ns"] and not timing["inputs"],
                    "Fixed output timing must expose when both partitions became readable")
            acks = timing["partition_acknowledgements"]
            require(len(acks) == 2 and acks[0]["bytes"] == len(first) + len(second) - 32 and
                    partitions[0] <= acks[0]["first_ns"] <= acks[0]["last_ns"] and
                    acks[1] == {"bytes": 0, "first_ns": None, "last_ns": None},
                    "Only token advancement may count each acknowledged page once")


def check_arbitrary_task(port, file):
    """验证 ARBITRARY 多缓冲中一个空闲消费者关闭后，另一消费者仍能读取完整 170000 行且首页 token 重放不变。"""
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
    """验证 BROADCAST 早到/迟到消费者获得相同页、ACK 前缀回收、封口前 EOS 不提前以及最终缓冲映射更新失败和成功边界。"""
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
    """验证广播保留字节与查询/节点内存账本一致，并发 Task 隔离，消费者关闭和最终封口后内存按消费者数释放。"""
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
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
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
        retained_bytes = info["outputBuffers"]["totalBufferedBytes"]
        retained = f"{retained_bytes}B"
        status = info["taskStatus"]
        require(retained_bytes > 0 and status["memoryReservation"] == status["peakMemoryReservation"] == retained and
                info["stats"]["userMemoryReservation"] == info["stats"]["peakUserMemoryReservation"] == retained,
                f"Task must report its retained output and peak: {status['memoryReservation']} vs {retained}")

        def pool():
            """读取并解析 /v1/memory 的节点内存池快照。"""
            code, _, body = call("GET", "/v1/memory")
            require(code == 200, "Could not read node memory")
            return json.loads(body)["pool"]

        def reservations(task_ids):
            """汇总 Task 保留字节并核对全局、查询和 Task 三级内存账。"""
            snapshot = pool()
            by_query = {}
            for task_id in task_ids:
                query_id = task_id.split(".")[0]
                by_query[query_id] = by_query.get(query_id, 0) + retained_bytes
            require(snapshot["reservedBytes"] == retained_bytes * len(task_ids) and
                    snapshot["queryMemoryReservations"] == by_query and
                    snapshot["taskMemoryReservations"] == dict.fromkeys(task_ids, retained_bytes) and
                    snapshot["reservedRevocableBytes"] == 0 and not snapshot["taskMemoryRevocableReservations"],
                    f"Node memory does not reconcile with retained pages: {snapshot}")

        producer_id = "broadcast.0.0.0"
        extra_ids = ("broadcast.1.0.0", "other.0.0.0")
        for task_id in extra_ids:
            path = "/v1/task/" + task_id
            require(call("POST", path, document)[0] == 200, "Could not admit concurrent Task")
            deadline = time.monotonic() + 5
            while json.loads(call("GET", path + "/status")[2])["memoryReservation"] != retained:
                require(time.monotonic() < deadline, "Concurrent Task did not retain a page")
                time.sleep(0.01)
        reservations((producer_id, *extra_ids))
        for task_id in extra_ids:
            code, _, body = call("DELETE", "/v1/task/" + task_id + "?abort=false")
            status = json.loads(body)["taskStatus"]
            require(code == 200 and status["state"] == "CANCELED" and
                    status["memoryReservation"] == "0B" and status["peakMemoryReservation"] == retained,
                    "Canceled Task did not return its reservation")
        reservations((producer_id,))

        token = page["x-trino-page-end-sequence-id"]
        code, waiting, _ = call("GET", first + "/" + token)
        require(code == 204 and waiting["x-trino-buffer-complete"] == "false" and
                waiting["x-trino-page-end-sequence-id"] == token,
                "Broadcast announced EOS before the coordinator sealed its consumers")
        require(info["taskStatus"]["outputBufferStatus"]["overutilized"],
                "Coordinator was not told that broadcast needs to finish scheduling its consumers")
        code, _, replay = call("GET", second + "/0")
        require(code == 200 and replay == data, "Late consumer missed broadcast pages before sealing")
        reservations((producer_id,))

        final = {**document, "fragment": None, "splitAssignments": []}
        final["outputIds"] = {**document["outputIds"], "version": 2, "noMoreBufferIds": True, "buffers": {"0": 0, "1": 0}}
        code, _, body = call("POST", task, final)
        require(code == 200 and not json.loads(body)["taskStatus"]["outputBufferStatus"]["overutilized"],
                "Final broadcast configuration did not release the scheduling wait")
        for index, consumer_path in enumerate((first, second)):
            code, eos, _ = call("GET", consumer_path + "/" + token)
            require(code == 204 and eos["x-trino-buffer-complete"] == "true" and
                    eos["x-trino-page-end-sequence-id"] == token, "Sealed broadcast did not return EOS at the same token")
            reservations((producer_id,) if index == 0 else ())
            require(call("DELETE", consumer_path)[0] == 204, "Broadcast consumer did not close")
        code, _, body = call("DELETE", task + "?abort=false")
        require(code == 200 and json.loads(body)["taskStatus"]["state"] == "FINISHED",
                "Coordinator cleanup changed the terminal state of a drained broadcast")
        status = json.loads(call("GET", task + "/status")[2])
        require(status["memoryReservation"] == "0B" and status["peakMemoryReservation"] == retained,
                "Finished Task must keep only its peak reservation")


def check_node_query_memory(executable, directory):
    """在极小 per-node 限额和 overcommit、0 字节边界下验证 Task 状态、错误码、内存余额、兄弟查询隔离和取消后的零保留。"""
    headers, env = fixture_auth()
    document = request(directory / "broadcast-http-fixture.parquet")
    handle = document["fragment"]["outputPartitioningScheme"]["partitioning"]["handle"]["connectorHandle"]
    handle.update(partitioning="FIXED", function="BROADCAST")
    document["outputIds"].update(type="BROADCAST", noMoreBufferIds=False)
    env["XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES"] = "128"
    with running_worker(executable, CATALOG, directory, ("1", "native-memory", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
            code, _, payload = fetch(port, method, path, body, headers)
            return code, json.loads(payload) if payload else None

        def submit(task, state, properties):
            """提交带会话限额的 Task，轮询终态并断言预期状态和错误码。"""
            update = {**document, "session": {"systemProperties": properties}}
            path = "/v1/task/" + task
            require(call("POST", path, update)[0] == 200, "Task with a valid memory limit was not admitted")
            deadline = time.monotonic() + 5
            while True:
                code, status = call("GET", path + "/status")
                if code == 200 and status["state"] != "RUNNING":
                    break
                require(time.monotonic() < deadline, "Task did not settle")
                time.sleep(0.01)
            require(status["state"] == state, f"Unexpected state under per-node limit: {status}")
            if state == "FAILED":
                require(status["failures"][0]["errorCode"]["name"] == "EXCEEDED_LOCAL_MEMORY_LIMIT" and
                        status["memoryReservation"] == "0B", "Over-limit Task must fail with no retained bytes")
            return status

        lower = {"query_max_memory_per_node": "0.08 kB"}
        first = submit("limited.0.0.0", "FLUSHING", lower)
        other = submit("control.0.0.0", "FLUSHING", lower)
        require(first["memoryReservation"] == other["memoryReservation"] == "59B", "Unexpected fixture page size")
        submit("limited.1.0.0", "FAILED", lower)
        _, pool = call("GET", "/v1/memory")
        require(pool["pool"]["queryMemoryReservations"] == {"limited": 59, "control": 59},
                "Failing a reservation must preserve sibling and independent query balances")
        for task in ("limited.0.0.0", "control.0.0.0"):
            code, info = call("DELETE", "/v1/task/" + task)
            require(code == 200 and info["taskStatus"]["memoryReservation"] == "0B", "Cancel leaked retained pages")
        submit("larger.0.0.0", "FLUSHING", {"query_max_memory_per_node": "1GB"})
        submit("larger.1.0.0", "FLUSHING", {"query_max_memory_per_node": "1GB"})
        submit("larger.2.0.0", "FAILED", {"query_max_memory_per_node": "1GB"})
        for task in ("larger.0.0.0", "larger.1.0.0"):
            call("DELETE", "/v1/task/" + task)
        submit("overcommit.0.0.0", "FLUSHING",
               {"query_max_memory_per_node": "0B", "resource_overcommit": "true"})
        call("DELETE", "/v1/task/overcommit.0.0.0")
        failed = submit("zero.0.0.0", "FAILED", {"query_max_memory_per_node": "0B"})
        # 广播生产者可能在另一消费者第一次取页前已超限，不能让未知分区覆盖上游错误。
        late = "/v1/task/zero.0.0.0/results/1/"
        code, result, body = fetch(port, "GET", late + "0", headers=headers)
        require(code == 204 and not body and result["x-trino-task-failed"] == "true" and
                result["x-trino-task-instance-id"] == str(failed["taskInstanceId"]) and
                result["x-trino-page-end-sequence-id"] == "0", f"Late broadcast lost producer failure: {code}")
        require(fetch(port, "GET", late + "1", headers=headers)[0] == 404,
                "A late failure response must not create a broadcast consumer")
        _, pool = call("GET", "/v1/memory")
        require(pool["pool"]["reservedBytes"] == 0 and not pool["pool"]["taskMemoryReservations"],
                "Per-node limit test left memory reserved")


def check_node_exchange_memory(executable, directory):
    """验证 Exchange 池硬上限、超限 Task 的错误消息和零保留，以及删除消费者后配额可被后续 Task 复用。"""
    headers, env = fixture_auth()
    env.update(XDUCKDB_EXCHANGE_MEMORY_BYTES="118", XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES="59")
    document = request(directory / "broadcast-http-fixture.parquet")
    handle = document["fragment"]["outputPartitioningScheme"]["partitioning"]["handle"]["connectorHandle"]
    handle.update(partitioning="FIXED", function="BROADCAST")
    document["outputIds"].update(type="BROADCAST", noMoreBufferIds=False)
    with running_worker(executable, CATALOG, directory, ("1", "native-exchange-cap", "fixture"), env) as (port, _):
        def submit(task, expected, properties=None):
            """提交 Exchange 内存限额 Task，等待终态并返回 Task 路径和状态。"""
            path = "/v1/task/" + task
            update = {**document, "session": {"systemProperties": properties or {}}}
            require(fetch(port, "POST", path, update, headers)[0] == 200, f"{task}: Task was not admitted")
            deadline = time.monotonic() + 5
            while True:
                code, _, payload = fetch(port, "GET", path + "/status", headers=headers)
                if code == 200:
                    status = json.loads(payload)
                    if status["state"] != "RUNNING":
                        break
                require(time.monotonic() < deadline, f"{task}: Task did not settle")
                time.sleep(0.01)
            require(status["state"] == expected, f"{task}: unexpected state {status['state']}, expected {expected}")
            return path, status

        first, _ = submit("one.0.0.0", "FLUSHING")
        second, _ = submit("two.0.0.0", "FLUSHING")
        third, rejected = submit("three.0.0.0", "FAILED", {"resource_overcommit": "true"})
        failure = rejected["failures"][0]
        require(failure["errorCode"]["name"] == "EXCEEDED_LOCAL_MEMORY_LIMIT" and
                failure["message"] == "Worker exceeded its Exchange memory limit of 118 bytes" and
                rejected["memoryReservation"] == "0B", "Node exhaustion did not preserve the error and zero balance")
        code, result_headers, body = fetch(port, "GET", third + "/results/0/0", headers=headers)
        require(code == 204 and result_headers["x-trino-task-failed"] == "true" and not body,
                "Node exhaustion published a page")
        pool = json.loads(fetch(port, "GET", "/v1/memory", headers=headers)[2])["pool"]
        require(pool["maxBytes"] == pool["reservedBytes"] == 118 and
                pool["queryMemoryReservations"] == {"one": 59, "two": 59} and
                pool["taskMemoryReservations"] == {"one.0.0.0": 59, "two.0.0.0": 59},
                "Node snapshot did not preserve the two admitted queries")
        require(fetch(port, "DELETE", first, headers=headers)[0] == 200, "First Query did not release pages")
        replacement, _ = submit("three.1.0.0", "FLUSHING")
        for path in (second, replacement):
            require(fetch(port, "DELETE", path, headers=headers)[0] == 200, "Task cancellation failed")
        pool = json.loads(fetch(port, "GET", "/v1/memory", headers=headers)[2])["pool"]
        require(pool["reservedBytes"] == 0 and not pool["queryMemoryReservations"] and
                not pool["taskMemoryReservations"], "Node quota test left Exchange memory reserved")


def check_duckdb_resource_failures(executable, directory, *, allocation_only=False):
    """启动受控内存、spill、allocation 预算场景，验证错误分类、脱敏诊断、失败后无页和无内存残留、spill 文件清理及后续控制查询可用。"""
    document = request(directory / "http-fixture.parquet")
    aggregation = copy.deepcopy(document)
    fragment = aggregation["fragment"]
    scheme = fragment["outputPartitioningScheme"]
    key = scheme["outputLayout"][0]
    count = {"name": "count", "type": "bigint"}
    scheme["outputLayout"].append(count)
    scheme["partitioning"]["handle"]["connectorHandle"].update(partitioning="FIXED", function="HASH")
    scheme["partitioning"]["arguments"] = [{"expression": {"@type": "reference", **key}}]
    scheme["bucketToPartition"] = [0]
    fragment["root"]["table"]["connectorHandle"].update(specId=0, partitionSpecJsons={"0": '{"spec-id":0,"fields":[]}'})
    aggregation["splitAssignments"][0]["splits"][0]["split"]["connectorSplit"]["specId"] = 0
    fragment["root"] = {
        "@type": "aggregation", "id": "18", "step": "PARTIAL",
        "aggregations": {"6|bigint|count": {"resolvedFunction": {
            "signature": {"name": {"catalogName": "system", "schemaName": "builtin", "functionName": "count"},
                          "argumentTypes": [], "returnType": "bigint"},
            "catalogHandle": "system:normal:system", "functionId": "count():bigint", "functionKind": "AGGREGATE",
        }, "arguments": [], "distinct": False}},
        "preGroupedSymbols": [],
        "groupingSets": {"groupingKeys": [key], "groupingSetCount": 1, "globalGroupingSets": []},
        "source": fragment["root"],
    }
    headers, base_env = fixture_auth()
    spill = directory / ("allocation-budget-spill" if allocation_only else "resource-failure-spill")
    spill.mkdir()
    cases = (("allocation", aggregation, "134217728", "2147483648", "4194304", "EXCEEDED_LOCAL_MEMORY_LIMIT",
              "DuckDB memory exhausted during pipeline", "spill=0 bytes"),) if allocation_only else (
        ("memory", document, "1", "2147483648", "", "EXCEEDED_LOCAL_MEMORY_LIMIT",
         "DuckDB memory exhausted during Parquet", "spill=0 bytes"),
        ("spill", aggregation, "4194304", "1", "", "EXCEEDED_SPILL_LIMIT",
         "DuckDB spill limit exceeded during pipeline", "spill=0/1 bytes"),
        ("parallel_spill", aggregation, "16777216", "1", "", "EXCEEDED_SPILL_LIMIT",
         "DuckDB spill limit exceeded during pipeline", "spill=0/1 bytes"),
    )
    invalid_diagnostics = []
    for name, update, memory, disk, allocation, expected_code, phase, spill_status in cases:
        env = dict(base_env, XDUCKDB_DUCKDB_MEMORY_BYTES=memory, XDUCKDB_DUCKDB_SPILL_BYTES=disk,
                   XDUCKDB_DUCKDB_ALLOCATION_BYTES=allocation,
                   XDUCKDB_DUCKDB_SPILL_DIRECTORY=str(spill), XDUCKDB_SCAN_AGGREGATION="true",
                   XDUCKDB_SHUTDOWN_GRACE_SECONDS="1")
        # 哈希聚合按线程预留内存。固定原单线程 4 MiB 边界，双线程另留足启动空间以命中同一磁盘上限。
        if name in ("spill", "parallel_spill"):
            env["XDUCKDB_DUCKDB_THREADS"] = "1" if name == "spill" else "2"
        task = f"/v1/task/{name}.0.0.0"
        with running_worker(executable, CATALOG, directory, ("1", "native-resources", "fixture"), env) as (port, _):
            def call(method, path, payload=None):
                """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
                return fetch(port, method, path, payload, headers)

            if allocation:
                metrics = json.loads(call("GET", "/v1/xduckdb/metrics")[2])
                initial = metrics.get("duckdb_allocation_reserved_bytes")
            require(call("POST", task, update)[0] == 200, f"{name}: request was not scheduled")
            deadline = time.monotonic() + 12
            while True:
                code, _, body = call("GET", task + "/status")
                status = json.loads(body)
                require(code == 200 and (not allocation or status["state"] != "FLUSHING") and
                        status["state"] != "FINISHED", f"{name}: resource probe unexpectedly completed")
                if status["state"] == "FAILED":
                    break
                require(time.monotonic() < deadline, f"{name}: resource probe never failed")
                time.sleep(0.01)
            failure = status["failures"][0]
            print(f"{name}: {failure.get('errorCode', {}).get('name')} {failure['message']}", flush=True)
            if (failure.get("errorCode", {}).get("name") != expected_code or
                    not failure["message"].startswith(phase) or "pool=" not in failure["message"] or
                    spill_status not in failure["message"] or str(directory) in failure["message"]):
                invalid_diagnostics.append(name)
            require(status["memoryReservation"] == "0B", f"{name}: failed Task retained pages")
            code, page, body = call("GET", task + "/results/0/0")
            require(code == 204 and page["x-trino-task-failed"] == "true" and not body,
                    f"{name}: failed Task exposed a result")
            pool = json.loads(call("GET", "/v1/memory")[2])["pool"]
            require(pool["reservedBytes"] == 0, f"{name}: failed Task left a page reservation")
            if name in ("spill", "parallel_spill", "allocation"):
                control = "/v1/task/control.0.0.0"
                small = request(directory / "broadcast-http-fixture.parquet")
                require(call("POST", control, small)[0] == 200, "Could not schedule the post-failure control")
                code, _, body = call("GET", control + "/results/0/0")
                require(code == 200 and list(rows_in_response(body)) == [0, 1, 2],
                        "The resource failure affected a later scan on the same Worker")
                require(call("DELETE", control + "/results/0")[0] == 204, "Control result did not close")
            if allocation:
                require(metrics.get("duckdb_allocation_limit_bytes") == int(allocation) and initial is not None,
                        "Worker did not install the configured DuckDB allocation budget")
                balance = json.loads(call("GET", "/v1/xduckdb/metrics")[2])["duckdb_allocation_reserved_bytes"]
                require(balance == initial, f"DuckDB allocation did not return to baseline: {initial} -> {balance}")
        require(not any(path.is_file() for path in spill.rglob("*")), f"{name}: spill files survived Worker exit")
    require(not invalid_diagnostics, f"Expected bounded resource diagnostics for {invalid_diagnostics}")


def check_final_aggregation_over_join(executable, directory):
    """回放 FINAL 聚合直接消费本地 Join，且最外层 Join 使用上一个 Join 的右输入。"""
    key = {"name": "key", "type": "integer"}

    def remote(node, partition):
        """构造 remoteSource 计划节点，声明生产 Fragment、输出符号和 REPARTITION 交换。"""
        return {"@type": "remoteSource", "id": node, "sourceFragmentIds": [str(partition)],
                "outputs": [key], "retryPolicy": "NONE", "exchangeType": "REPARTITION"}

    def join(node, left, right):
        """构造 PARTITIONED INNER Join 节点及等值条件。"""
        return {"@type": "join", "id": node, "type": "INNER", "distributionType": "PARTITIONED",
                "left": left, "right": right, "criteria": [{"left": key, "right": key}],
                "leftOutputSymbols": [key], "rightOutputSymbols": [], "dynamicFilters": {},
                "maySkipOutputDuplicates": False}

    def repartition(source):
        """构造本地 HASH REPARTITION Exchange 和输出布局。"""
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
        require(fetch(port, "DELETE", canceled + "?abort=false", headers=headers)[0] == 200,
                "Could not cancel the waiting Join")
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
        """构造 REPLICATED INNER Join，右输入来自可模拟的广播 RemoteSource。"""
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
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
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
            """按 Consumer 确认集合控制广播 Page 释放，并记录首次读取和 ACK。"""
            def do_GET(self):
                """处理 HTTP GET 请求，按当前测试场景返回固定响应、代理上游或模拟等待。"""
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
                """处理 HTTP DELETE 请求，模拟结果缓冲或任务删除合同。"""
                task, _, consumer = self.path.split("/")[-3:]
                with lock:
                    closed.add((int(task.split(".")[1]), int(consumer)))
                self.send_response(204)
                self.end_headers()

            def log_message(self, *args):
                """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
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
                    """分页读取指定 Task 直到 EOS，关闭结果缓冲并返回排序后的行。"""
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
                    code, _, body = call("GET", task + "/exchange-timing")
                    require(code == 200, "Join exchange timing is missing")
                    inputs = json.loads(body)["inputs"]
                    require(len(inputs) == 2 and {edge["producer"] for edge in inputs} ==
                            {"broadcastjoin.1.0.0", "broadcastjoin.2.0.0"} and
                            all(0 <= edge["first_request_ns"] <= edge["first_input_ns"] <= edge["last_input_ns"]
                                <= edge["eos_ns"] for edge in inputs),
                            "The Join must record distinct, ordered milestones for both broadcast inputs")
                    require(all(edge["accepted_bytes"] == 2 * (len(payload) - 16) and edge["accepted_pages"] == 2
                                for edge in inputs), "The Join must count accepted serialized pages per producer")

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


def check_node_physical_stats(executable, directory):
    """在节点模式排空三行 Parquet Task 后，验证完整 TaskInfo 的物理输入统计。"""
    headers, env = fixture_auth()
    document = request(directory / "broadcast-http-fixture.parquet")
    task = "/v1/task/physicalstats.0.0.0"
    with running_worker(executable, CATALOG, directory,
                        ("1", "native-physical-stats", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            """通过带 fixture 鉴权的节点请求读取结果或 TaskInfo。"""
            return fetch(port, method, path, body, headers)

        code, _, body = call("POST", task, document)
        require(code == 200, f"Node-mode physical stats task was not admitted: {body!r}")
        token = 0
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            code, result_headers, body = call("GET", f"{task}/results/0/{token}")
            require(code in (200, 204), "Physical stats result read failed")
            if code == 200:
                list(rows_in_response(body))
                token = int(result_headers["x-trino-page-end-sequence-id"])
                require(call("GET", f"{task}/results/0/{token}/acknowledge")[0] == 200,
                        "Physical stats page ACK failed")
            if result_headers["x-trino-buffer-complete"] == "true":
                break
            time.sleep(0.01)
        else:
            raise RuntimeError("Physical stats task did not complete result production")
        require(call("DELETE", f"{task}/results/0")[0] == 204, "Physical stats output close failed")
        deadline = time.monotonic() + 10
        state = ""
        while time.monotonic() < deadline:
            code, _, body = call("GET", task + "/status")
            state = json.loads(body)["state"] if code == 200 else ""
            if state == "FINISHED":
                break
            time.sleep(0.02)
        require(state == "FINISHED", f"Physical stats task did not finish: {state}")
        code, _, body = call("GET", task)
        require(code == 200, "Terminal full TaskInfo is missing")
        stats = json.loads(body)["stats"]
        require(stats["physicalInputDataSize"].endswith("B") and
                int(stats["physicalInputDataSize"][:-1]) > 0,
                "Physical input bytes must be derived from selected Parquet column chunks")
        require(stats["physicalInputPositions"] == 3,
                "Physical input positions must include all three fixture rows")
        require(stats["physicalInputReadTime"] != "0s",
                "Physical input read time must be sampled")
        require(stats["processedInputDataSize"].endswith("B") and
                int(stats["processedInputDataSize"][:-1]) == 3 * 9,
                "Processed input bytes must count the three returned BIGINT positions")
        require(stats["processedInputPositions"] == 3,
                "Processed input positions must count the three returned rows")
        print("Node TaskInfo physical Parquet metrics: PASS")


def check_split_queue_capacity(executable, directory):
    """验证 pending 拥塞返回可重试 503，单批超过空队列上限返回永久 413。"""
    document = request(directory / "http-fixture.parquet")
    open_document = copy.deepcopy(document)
    open_document["splitAssignments"][0]["noMoreSplits"] = False
    env = dict(os.environ, XDUCKDB_MAX_PENDING_SPLITS_PER_TASK="1",
               XDUCKDB_MAX_TRACKED_SPLITS_PER_TASK="100")
    with running_worker(executable, CATALOG, directory, env=env) as (port, _):
        task = TASK
        limited = copy.deepcopy(open_document)
        limited["splitAssignments"][0]["splits"] = [
            copy.deepcopy(limited["splitAssignments"][0]["splits"][0]),
            copy.deepcopy(limited["splitAssignments"][0]["splits"][0]),
        ]
        limited["splitAssignments"][0]["splits"][0]["sequenceId"] = 1
        limited["splitAssignments"][0]["splits"][1]["sequenceId"] = 2
        code, headers, body = fetch(port, "POST", task, limited)
        require(code == 413, f"Initial oversized split batch returned {code}: {body!r}")
        require(headers.get("x-xduckdb-unavailable-reason") == "split_queue_batch_too_large",
                "Permanent batch rejection must expose the stable reason header")
        require("retry-after" not in headers, "Permanent rejection must not suggest retry")
        require(json.loads(body)["retryable"] is False, "Permanent rejection body must mark retryable false")
        require(fetch(port, "GET", task)[0] == 404, "Rejected initial batch must not register a Task")

        code, _, body = fetch(port, "POST", task, open_document)
        require(code == 200, f"Single split after rejection must be admitted: {body!r}")
        replay = copy.deepcopy(open_document)
        require(fetch(port, "POST", task, replay)[0] == 200,
                "Identical split replay must remain idempotent under capacity")
        blocked = copy.deepcopy(open_document)
        blocked["splitAssignments"][0]["splits"][0]["sequenceId"] = 2
        require(fetch(port, "POST", task, blocked)[0] == 200,
                "Second split must fill the pending occupancy limit")
        overflow = copy.deepcopy(open_document)
        overflow["splitAssignments"][0]["splits"] = [
            copy.deepcopy(overflow["splitAssignments"][0]["splits"][0])
        ]
        overflow["splitAssignments"][0]["splits"][0]["sequenceId"] = 3
        code, headers, body = fetch(port, "POST", task, overflow)
        require(code == 503, f"Incremental oversized split returned {code}: {body!r}")
        require(headers.get("x-xduckdb-unavailable-reason") == "split_queue_capacity",
                "Incremental capacity rejection must use the same reason")
        require(headers.get("retry-after") == "1",
                "Pending occupancy rejection must suggest retry after one second")
        require(json.loads(body)["retryable"] is True,
                "Pending occupancy rejection body must mark retryable true")
        status = json.loads(fetch(port, "GET", task + "/status")[2])
        require(status["state"] == "RUNNING",
                f"Rejected incremental batch must leave the Task usable: {status['state']}")
        require(fetch(port, "DELETE", task)[0] == 200, "Capacity test Task cleanup failed")
    tracked_headers, tracked_auth_env = fixture_auth()
    tracked_env = {**tracked_auth_env, "XDUCKDB_MAX_PENDING_SPLITS_PER_TASK": "100",
                   "XDUCKDB_MAX_TRACKED_SPLITS_PER_TASK": "1"}
    with running_worker(executable, CATALOG, directory, ("1", "native-capacity", "fixture"),
                        env=tracked_env) as (tracked_port, _):
        tracked_task = "/v1/task/trackedcapacity.0.0.0"
        tracked_document = copy.deepcopy(open_document)
        code, _, body = fetch(tracked_port, "POST", tracked_task, tracked_document, tracked_headers)
        require(code == 200, f"First tracked split must be admitted: {code} {body!r}")
        next_tracked = copy.deepcopy(open_document)
        next_tracked["splitAssignments"][0]["splits"][0]["sequenceId"] = 3
        code, headers, body = fetch(tracked_port, "POST", tracked_task, next_tracked, tracked_headers)
        require(code == 413, f"Tracked lifetime overflow returned {code}: {body!r}")
        require(headers.get("x-xduckdb-unavailable-reason") == "split_queue_tracked_limit",
                "Tracked capacity rejection must expose the stable reason header")
        require("retry-after" not in headers, "Tracked lifetime rejection must not suggest retry")
        require(json.loads(body)["retryable"] is False,
                "Tracked rejection body must mark retryable false")
        metrics = json.loads(fetch(tracked_port, "GET", "/v1/xduckdb/metrics", headers=tracked_headers)[2])
        require(metrics["task_http_413"]["split_queue_tracked_limit"] >= 1,
                f"Tracked rejection must increment task_http_413: {metrics}")
        require(fetch(tracked_port, "DELETE", tracked_task, headers=tracked_headers)[0] == 200,
                "Tracked capacity test Task cleanup failed")
    print("HTTP split queue capacity backpressure: PASS")


def check_thread_settings(executable, directory):
    """验证两组线程配置分别生效，非法输入必须在绑定端口前失败。"""
    for key in ("XDUCKDB_DUCKDB_THREADS", "XDUCKDB_COMPUTE_THREADS"):
        for value in ("0", "65", "2x", "-1"):
            result = subprocess.run([executable, "0", CATALOG, str(directory)], timeout=10,
                                    env={**os.environ, key: value}, capture_output=True, text=True)
            require(result.returncode == 1 and key in result.stderr and not result.stdout,
                    f"Unexpected startup result for {key}={value}")
    # 每次只改一个线程池。完成同一请求后取样，排除 HTTP 线程还未启动的窗口。
    counts = []
    for duckdb, compute in ((1, 2), (None, None), (3, 2), (3, 4)):
        env = dict(os.environ)
        for key, value in (("XDUCKDB_DUCKDB_THREADS", duckdb), ("XDUCKDB_COMPUTE_THREADS", compute)):
            if value is None:
                env.pop(key, None)
            else:
                env[key] = str(value)
        with running_worker(executable, CATALOG, directory, env=env) as (port, worker):
            check(port, directory / "http-fixture.parquet")
            if sys.platform == "linux":
                counts.append(len(list(Path(f"/proc/{worker.pid}/task").iterdir())))
    if counts:
        require([n - counts[0] for n in counts] == [0, 1, 2, 4],
                f"Unexpected Worker thread counts for 1/2, default, 3/2, 3/4: {counts}")


def main():
    """解析 Worker 可执行文件、fixture 目录和可选 httpfs 路径，依次运行 HTTP、Exchange、内存和生命周期合同检查。"""
    with tempfile.TemporaryDirectory(prefix="local-http-", dir=os.getcwd()) as name:
        subprocess.run([sys.argv[2], "--make-fixture"], cwd=name, check=True, timeout=30)
        if len(sys.argv) == 4:
            if sys.argv[3] == "--readiness":
                check_readiness(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--delete-before-update":
                check_delete_before_update(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--early-buffer-close":
                check_early_buffer_close(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--early-partition-close":
                check_early_partition_close(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--early-broadcast-close":
                check_early_broadcast_close(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--early-buffer-close-retry":
                check_early_buffer_close_retry(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--early-arbitrary-close":
                check_early_arbitrary_close(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--broadcast-join":
                check_broadcast_join_progress(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--node-query-memory":
                check_node_query_memory(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--split-capacity":
                check_split_queue_capacity(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--node-exchange-memory":
                check_node_exchange_memory(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--duckdb-resource-failures":
                check_duckdb_resource_failures(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--duckdb-allocation-budget":
                check_duckdb_resource_failures(sys.argv[1], Path(name), allocation_only=True)
                return
            if sys.argv[3] == "--exchange-resource-failure":
                check_exchange_resource_failure(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--runner-shutdown":
                check_runner_shutdown(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--control-lease":
                check_control_lease_expiry(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--plain-limit":
                check_partial_limit(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--node-plan-rejection":
                check_node_plan_rejection(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--grouped-remote-inputs":
                check_grouped_remote_inputs(sys.argv[1], Path(name))
                return
            if sys.argv[3] == "--hash-output-capacity":
                check_hash_output_capacity(sys.argv[1], Path(name))
                return
            check_slow_scan_http_progress(sys.argv[1], Path(name), Path(sys.argv[3]).resolve(strict=True))
            return
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check(port, Path(name) / "http-fixture.parquet")
        check_thread_settings(sys.argv[1], Path(name))
        check_node_physical_stats(sys.argv[1], Path(name))
        check_split_queue_capacity(sys.argv[1], Path(name))
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check_partitioned_task(port, Path(name) / "http-fixture.parquet")
        check_hash_output_capacity(sys.argv[1], Path(name))
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check_arbitrary_task(port, Path(name) / "hash-http-fixture.parquet")
        with running_worker(sys.argv[1], CATALOG, name) as (port, _):
            check_broadcast_task(port, Path(name) / "hash-http-fixture.parquet")
        check_broadcast_sealing(sys.argv[1], Path(name))
        check_node_query_memory(sys.argv[1], Path(name))
        check_node_exchange_memory(sys.argv[1], Path(name))
        check_duckdb_resource_failures(sys.argv[1], Path(name))
        check_duckdb_resource_failures(sys.argv[1], Path(name), allocation_only=True)
        check_exchange_resource_failure(sys.argv[1], Path(name))
        check_delete_before_update(sys.argv[1], Path(name))
        check_early_buffer_close(sys.argv[1], Path(name))
        check_early_partition_close(sys.argv[1], Path(name))
        check_early_broadcast_close(sys.argv[1], Path(name))
        check_early_buffer_close_retry(sys.argv[1], Path(name))
        check_early_arbitrary_close(sys.argv[1], Path(name))
        check_concurrent_tasks(sys.argv[1], Path(name))
        check_partial_limit(sys.argv[1], Path(name))
        check_node_plan_rejection(sys.argv[1], Path(name))
        check_grouped_remote_inputs(sys.argv[1], Path(name))
        check_node_request_burst(sys.argv[1], Path(name))
        check_admission_and_long_poll(sys.argv[1], Path(name))
        check_control_lease_expiry(sys.argv[1], Path(name))
        check_final_aggregation_over_join(sys.argv[1], Path(name))
        check_broadcast_join_progress(sys.argv[1], Path(name))
        check_readiness(sys.argv[1], Path(name))
        check_shutdown(sys.argv[1], Path(name))
        check_runner_shutdown(sys.argv[1], Path(name))


if __name__ == "__main__":
    main()
