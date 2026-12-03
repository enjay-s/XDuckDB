"""用隔离的 Compose 项目验证原版 Trino 与两个 XDuckDB Worker。"""

import argparse
from collections import Counter
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "java-reference"))
from verify import execute, fetch
from verify_native_scan import run_expected_failure, run_query
from verify_projection_suite import wait_for_worker_nodes


def wait_for_coordinator(endpoint):
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        try:
            info = fetch(endpoint + "/v1/info")
            if info["nodeVersion"]["version"] != "484":
                raise RuntimeError("Expected Trino 484")
            if not info["starting"]:
                return
        except OSError:
            pass
        time.sleep(1)
    raise TimeoutError("Trino coordinator did not start")


def verify(java, native):
    wait_for_coordinator(java)
    wait_for_coordinator(native)
    wait_for_worker_nodes(native, {"native-a", "native-b"}, settle=6)
    table = "lake.demo.orders"
    deadline = time.monotonic() + 45
    while True:
        try:
            execute(java, "CREATE SCHEMA IF NOT EXISTS lake.demo")
            break
        except RuntimeError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(1)
    execute(java, f"CREATE TABLE {table} (id BIGINT, amount BIGINT) WITH (format_version=2)")
    execute(java, f"INSERT INTO {table} VALUES (1, 10), (2, NULL), (3, 7)")
    execute(java, f"INSERT INTO {table} VALUES (4, 5), (5, 5)")
    snapshot_query = 'SELECT snapshot_id FROM lake.demo."orders$snapshots" ORDER BY committed_at DESC LIMIT 1'
    _, before = execute(java, snapshot_query)
    snapshot_id = before[0][0]
    source = f"{table} FOR VERSION AS OF {snapshot_id}"
    _, files = execute(java, 'SELECT file_path FROM lake.demo."orders$files"')
    if len(files) < 2 or any(not row[0].startswith("s3://xduckdb-tables/") for row in files):
        raise RuntimeError("Expected at least two S3-backed Iceberg files")
    sql = f"SELECT a.id, b.id FROM {source} a JOIN {source} b ON a.amount = b.amount"
    session = "join_distribution_type=PARTITIONED"
    java_id, rows = execute(java, sql, session)
    result = run_query(native, sql, session)
    tasks = result["tasks"]
    expected = Counter([(1, 1), (3, 3), (4, 4), (4, 5), (5, 4), (5, 5)])
    if Counter(map(tuple, rows)) != expected or Counter(map(tuple, result["rows"])) != expected:
        raise RuntimeError("Partitioned Join results differ")
    stages = {task[0] for task in tasks}
    if len(stages) != 3 or len(tasks) != 6 or any(
            {task[2] for task in tasks if task[0] == stage} != {"native-a", "native-b"} for stage in stages):
        raise RuntimeError("Expected three stages on both Native Workers")
    addresses = {"native-a": "172.29.84.11", "native-b": "172.29.84.12"}
    if any(state != "FINISHED" or result["task_endpoints"][task_id] != f"http://{addresses[node]}:8080/v1/task/{task_id}"
           for _, task_id, node, state in tasks) or {row[1] for row in result["exchange_consumers"]} != set(addresses):
        raise RuntimeError("Native Task endpoints or Exchange routes differ")
    denied = run_expected_failure(native, f"INSERT INTO {table} VALUES (99, 99)", "PERMISSION_DENIED")
    _, after = execute(java, snapshot_query)
    if after != before:
        raise RuntimeError("Read-only verification changed the Iceberg snapshot")
    return {"snapshot_id": snapshot_id, "source_files": [row[0] for row in files],
            "java_query_id": java_id, "write_denied": denied, "native": result}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--compose", nargs="+", default=["docker", "compose"], help="Compose CLI 命令")
    parser.add_argument("--build-jobs", type=int, choices=range(1, 21), default=2)
    parser.add_argument("--skip-build", action="store_true", help="复用已构建的 xduckdb:trino-484 镜像")
    args = parser.parse_args()
    root = args.output_dir.resolve()
    root.mkdir(parents=True, mode=0o700)
    project = f"xduckdb-demo-{secrets.token_hex(4)}"
    with socket.socket() as native_listener, socket.socket() as java_listener:
        for listener in (native_listener, java_listener):
            listener.bind(("127.0.0.1", 0))
        native_port = native_listener.getsockname()[1]
        java_port = java_listener.getsockname()[1]
    reader = secrets.token_urlsafe(32)
    writer = secrets.token_urlsafe(32)
    s3_config = root / "s3.json"
    s3_config.write_text(json.dumps({"identities": [
        {"name": "writer", "credentials": [{"accessKey": "fixture-writer", "secretKey": writer}], "actions": ["Admin"]},
        {"name": "reader", "credentials": [{"accessKey": "fixture-reader", "secretKey": reader}],
         "actions": ["Read:xduckdb-tables", "List:xduckdb-tables"]},
    ]}))
    # 宿主输出目录为 0700，容器内的 SeaweedFS 降权用户需要读取此挂载文件。
    s3_config.chmod(0o444)
    env = dict(os.environ, XDUCKDB_TRINO_SHARED_SECRET=secrets.token_urlsafe(32),
               XDUCKDB_FIXTURE_READ_SECRET=reader, XDUCKDB_FIXTURE_WRITE_SECRET=writer,
               XDUCKDB_FIXTURE_S3_CONFIG=str(s3_config), XDUCKDB_NATIVE_PORT=str(native_port),
               XDUCKDB_JAVA_PORT=str(java_port), BUILD_JOBS=str(args.build_jobs))
    compose = [*args.compose, "-p", project, "-f", str(Path(__file__).with_name("compose.yaml").resolve())]
    try:
        if not args.skip_build:
            subprocess.run([*compose, "build", "native-a"], env=env, check=True)
        subprocess.run([*compose, "up", "-d", "--no-build"], env=env, check=True)
        result = verify(f"http://127.0.0.1:{java_port}", f"http://127.0.0.1:{native_port}")
        images = subprocess.check_output([*compose, "images", "--format", "json"], env=env, text=True)
        result["images"] = json.loads(images)
        (root / "result.json").write_text(json.dumps(result, indent=2) + "\n")
        print(f"{result['native']['query_id']}: three stages, six Native Tasks and six Java-matched rows")
    finally:
        try:
            subprocess.run([*compose, "down", "--volumes"], env=env, check=True, timeout=90)
        finally:
            s3_config.unlink()


if __name__ == "__main__":
    main()
