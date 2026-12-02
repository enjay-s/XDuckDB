"""通过回环 HTTP 验证客户端如何读取、确认和关闭本地 Iceberg Task。"""

import copy
from contextlib import contextmanager
import http.client
import json
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import tempfile


TASK = "/v1/task/local"
RESULT = TASK + "/results/0/"
ROWS = 1_000_000
CATALOG = "lake:normal:fixture"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def fetch(port, method, path, payload=None):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        body = None if payload is None else json.dumps(payload)
        connection.request(method, path, body=body, headers={
            "Content-Type": "application/json",
            "X-Trino-Max-Size": "32kB",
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
    print("Loopback Task POST, replay, result GET, acknowledge, output close and typed rows: PASS")


@contextmanager
def running_worker(executable, catalog, directory):
    with subprocess.Popen([executable, "0", catalog, str(directory)], stdout=subprocess.PIPE,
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


def main():
    with tempfile.TemporaryDirectory(prefix="local-http-", dir=os.getcwd()) as name:
        subprocess.run([sys.argv[2], "--make-fixture"], cwd=name, check=True, timeout=30)
        with running_worker(sys.argv[1], CATALOG, name) as port:
            check(port, Path(name) / "http-fixture.parquet")


if __name__ == "__main__":
    main()
