"""通过真实 Worker 和受控分区生产者验证 Join 提前取页。"""

import copy
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from local_worker_http import CATALOG, fetch, fixture_auth, request, require, rows_in_response, running_worker


def join_request(document, peer_port, query):
    """深拷贝基线 Task，把扫描根替换为两路 PARTITIONED RemoteSource Join，并注入对应 Direct Exchange split；该构造不启动真实上游。"""
    update = copy.deepcopy(document)
    fragment = update["fragment"]
    fragment["partitionedSources"] = []
    left = fragment["outputPartitioningScheme"]["outputLayout"][0]
    right = {"name": "build_key", "type": "bigint"}
    sources = []
    update["splitAssignments"] = []
    for stage, key in enumerate((left, right), 1):
        node = f"remote-{stage}"
        producer = f"{query}.{stage}.0.0"
        sources.append({"@type": "remoteSource", "id": node, "sourceFragmentIds": [str(stage)],
                        "outputs": [key], "retryPolicy": "NONE", "exchangeType": "REPARTITION"})
        update["splitAssignments"].append({
            "planNodeId": node, "noMoreSplits": True, "splits": [{
                "sequenceId": stage, "planNodeId": node, "split": {
                    "catalogHandle": "$remote:normal:remote",
                    "connectorSplit": {"@type": "system:io.trino.split.RemoteSplit", "exchangeInput": {
                        "@type": "direct", "taskId": producer,
                        "location": f"http://127.0.0.1:{peer_port}/v1/task/{producer}/results/0",
                    }},
                },
            }],
        })
    fragment["root"] = {
        "@type": "join", "id": "join", "type": "INNER", "distributionType": "PARTITIONED",
        "left": sources[0], "right": sources[1], "criteria": [{"left": left, "right": right}],
        "leftOutputSymbols": [left], "rightOutputSymbols": [], "dynamicFilters": {}, "maySkipOutputDuplicates": False,
    }
    return update


def run_case(executable, directory, name, enabled, quota, cancel=False):
    """启动带预取开关和内存配额的 Worker，用可控慢 Peer 断言 Join 预取、背压、取消路径和进程资源清理。"""
    headers, env = fixture_auth()
    env.update(XDUCKDB_JOIN_PIPELINE="true", XDUCKDB_SHUTDOWN_GRACE_SECONDS="1",
               XDUCKDB_EXCHANGE_PREFETCH=str(enabled).lower(), XDUCKDB_EXCHANGE_MEMORY_BYTES=str(quota),
               XDUCKDB_QUERY_MAX_MEMORY_PER_NODE_BYTES=str(quota))
    document = request(directory / "broadcast-http-fixture.parquet")
    build_seen, probe_seen, release_build, release_probe = (threading.Event() for _ in range(4))
    if not cancel:
        release_probe.set()
    tokens = {1: [], 2: []}
    closed = set()
    lock = threading.Lock()

    with running_worker(executable, CATALOG, directory, ("1", "native-prefetch", "fixture"), env) as (port, _):
        def call(method, path, body=None):
            """通过受信 fixture JWT 发起一次 HTTP 请求，并返回状态码、响应头和 JSON 或原始响应体。"""
            return fetch(port, method, path, body, headers)

        source = "/v1/task/prefetchfixture.0.0.0"
        code, _, _ = call("POST", source, document)
        require(code == 200, "Fixture Task was rejected")
        deadline = time.monotonic() + 5
        while True:
            code, page, payload = call("GET", f"{source}/results/0/0")
            if code == 200:
                break
            require(code == 204 and page["x-trino-task-failed"] == "false" and time.monotonic() < deadline,
                    "Fixture did not produce a page")
        require(list(rows_in_response(payload)) == [0, 1, 2], "Unexpected fixture rows")
        require(call("DELETE", f"{source}/results/0")[0] == 204, "Could not close the fixture output")

        class Peer(BaseHTTPRequestHandler):
            """可控上游 Peer，按 stage 和 token 返回 Join Page、204 等待或 503。"""
            def do_GET(self):
                """处理 HTTP GET 请求，按当前测试场景返回固定响应、代理上游或模拟等待。"""
                producer, _, _, sequence = self.path.split("/")[-4:]
                stage, token = int(producer.split(".")[1]), int(sequence)
                with lock:
                    tokens[stage].append(token)
                if stage == 2:
                    build_seen.set()
                else:
                    probe_seen.set()
                    if not release_probe.wait(5):
                        self.send_error(503)
                        return
                available = stage == 1 or release_build.is_set()
                send_page = available and token == 0
                self.send_response(200 if send_page else 204)
                self.send_header("X-Trino-Task-Instance-Id", str(stage))
                self.send_header("X-Trino-Page-Sequence-Id", str(token))
                self.send_header("X-Trino-Page-End-Sequence-Id", str(1 if available else 0))
                self.send_header("X-Trino-Buffer-Complete", str(available and token == 1).lower())
                self.send_header("X-Trino-Task-Failed", "false")
                if send_page:
                    self.send_header("Content-Type", "application/x-trino-pages")
                self.end_headers()
                if send_page:
                    self.wfile.write(payload)

            def do_DELETE(self):
                """处理 HTTP DELETE 请求，模拟结果缓冲或任务删除合同。"""
                producer = self.path.split("/")[-3]
                with lock:
                    closed.add(int(producer.split(".")[1]))
                self.send_response(204)
                self.end_headers()

            def log_message(self, *args):
                """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
                pass

        with ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
            thread = threading.Thread(target=peer.serve_forever)
            thread.start()
            task = f"/v1/task/{name}.3.0.0"
            try:
                update = join_request(document, peer.server_port, name)
                code, _, body = call("POST", task, update)
                require(code == 200, f"Partitioned Join was rejected: {code} {body!r}")
                require(build_seen.wait(5), "Join did not reach the build input")
                early = enabled and quota >= 4 * 1024 * 1024
                require(probe_seen.wait(2 if early else 0.2) == early, f"{name}: unexpected early probe request")
                if cancel:
                    def inflight_bytes():
                        """读取 Worker metrics 中的 Exchange 预取在途字节数。"""
                        return json.loads(call("GET", "/v1/xduckdb/metrics")[2])["exchange_prefetch_inflight_bytes"]

                    expected_credit = 1024 * 1024 + 16
                    require(inflight_bytes() == expected_credit, "In-flight response has no receive reservation")
                    require(call("DELETE", task + "?abort=false")[0] == 200,
                            "Could not cancel a Task with a pending response")
                    before = call("GET", task + "/exchange-timing")
                    require(before[0] == 200, "Canceled Task has no terminal timing")
                    require(inflight_bytes() == expected_credit, "Cancellation released an in-flight HTTP buffer")
                    release_probe.set()
                    deadline = time.monotonic() + 3
                    while inflight_bytes():
                        require(time.monotonic() < deadline, "Late response leaked its receive reservation")
                        time.sleep(0.01)
                    require(call("GET", task + "/exchange-timing")[2] == before[2],
                            "Late response changed the canceled Task")
                    require(json.loads(call("GET", task + "/status")[2])["state"] == "CANCELED",
                            "Late response reopened the canceled Task")
                    work = json.loads(before[2]).get("duckdb_work")
                    require(work is not None and work["remote_pages_decoded"] == work["input_rows"] == 0,
                            "Canceled input must not count pages that never entered DuckDB")
                else:
                    if early:
                        deadline = time.monotonic() + 3
                        while True:
                            pool = json.loads(call("GET", "/v1/memory")[2])["pool"]
                            if pool["taskMemoryReservations"].get(f"{name}.3.0.0") == len(payload):
                                require(pool["queryMemoryReservations"].get(name) == len(payload) and
                                        pool["reservedBytes"] == len(payload), "Prefetched page attribution differs")
                                break
                            require(time.monotonic() < deadline, "Prefetched page did not enter the retained memory pool")
                            time.sleep(0.01)
                        with lock:
                            require(tokens[1] == [0], f"Speculative GET acknowledged data before consumption: {tokens[1]}")
                    release_build.set()
                    rows, token = [], 0
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline:
                        code, page, body = call("GET", f"{task}/results/0/{token}")
                        require(code in (200, 204) and page["x-trino-task-failed"] == "false", "Join output failed")
                        if body:
                            rows.extend(rows_in_response(body))
                            token = int(page["x-trino-page-end-sequence-id"])
                        if page["x-trino-buffer-complete"] == "true":
                            break
                    else:
                        raise RuntimeError("Join output did not reach EOS")
                    require(sorted(rows) == [0, 1, 2], "Join output lost or duplicated rows")
                    require(call("DELETE", f"{task}/results/0")[0] == 204, "Could not close the Join output")
                    _, readback, body = call("GET", task)
                    require(readback["x-xduckdb-pipeline-joins"] == "1" and
                            json.loads(body)["taskStatus"]["state"] == "FINISHED", "DuckDB Join did not finish")
                    code, _, body = call("GET", task + "/exchange-timing")
                    require(code == 200, "Partitioned Join terminal timing is missing")
                    work = json.loads(body).get("duckdb_work")
                    require(work is not None and work["remote_pages_decoded"] == 2 and work["input_rows"] == 6,
                            "Terminal timing must count exactly two decoded pages and six delivered rows")
                    require(all(work[key] > 0 for key in
                                ("page_framing_ns", "page_decode_ns", "input_chunk_ns", "join_step_ns")),
                            "Partitioned Join did not report framing, decoding, chunk conversion and pipeline work")
                    with lock:
                        require(closed == {1, 2} and all(t[-1] == 1 and set(t) == {0, 1} for t in tokens.values()),
                                f"Join lost token or EOS progress: {tokens}, {closed}")
                pool = json.loads(call("GET", "/v1/memory")[2])["pool"]
                require(pool["reservedBytes"] == 0 and not pool["queryMemoryReservations"] and
                        not pool["taskMemoryReservations"], "Join retained Exchange memory after termination")
                print(f"{name}: PASS", flush=True)
            finally:
                release_build.set()
                release_probe.set()
                if thread.is_alive():
                    peer.shutdown()
                thread.join()


if __name__ == "__main__":
    executable, fixture = (str(Path(path).resolve()) for path in sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="prefetch-", dir=Path.cwd()) as name:
        directory = Path(name)
        subprocess.run([fixture, "--make-fixture"], cwd=directory, check=True, timeout=30)
        mib = 1024 * 1024
        run_case(executable, directory, "enabled", True, 4 * mib)
        run_case(executable, directory, "disabled", False, 4 * mib)
        run_case(executable, directory, "lowquota", True, mib)
        run_case(executable, directory, "cancel", True, 4 * mib, cancel=True)
