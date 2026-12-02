"""用公开 Trino 484 发行包启动本地 Iceberg 差分测试。"""

import argparse
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import secrets
import socket
import sqlite3
import subprocess
import sys
import time

from verify import fetch


ENVIRONMENT = "xduckdb_fixture"


def choose_ports(hosts):
    with ExitStack() as stack:
        listeners = [stack.enter_context(socket.socket()) for _ in hosts]
        for listener, host in zip(listeners, hosts):
            listener.bind((host, 0))
        return [listener.getsockname()[1] for listener in listeners]


def start_trino(stack, launcher, root, port, coordinator, discovery, catalog, env, host="127.0.0.1"):
    etc = root / "etc"
    (etc / "catalog").mkdir(parents=True)
    (etc / "catalog" / "lake.properties").write_text(catalog)
    (etc / "node.properties").write_text(
        f"node.id={root.name}\nnode.environment={ENVIRONMENT}\nnode.data-dir={root / 'data'}\n"
        f"node.bind-ip={host}\nnode.internal-address={host}\n"
    )
    (etc / "jvm.config").write_text("-Xmx1G\n-XX:ActiveProcessorCount=2\n--add-modules=jdk.incubator.vector\n")
    (etc / "config.properties").write_text(
        f"coordinator={str(coordinator).lower()}\nhttp-server.http.port={port}\n"
        "node-scheduler.include-coordinator=false\nretry-policy=NONE\nenable-dynamic-filtering=false\n"
        "exchange.compression-codec=NONE\nprotocol.spooling.enabled=false\n"
        "internal-communication.http2.enabled=false\n"
        "internal-communication.shared-secret=${ENV:XDUCKDB_TRINO_SHARED_SECRET}\n"
        + discovery
    )
    command = [str(launcher), "--etc-dir", str(etc)]
    subprocess.run(command + ["start"], env=env, check=True)
    stack.callback(subprocess.run, command + ["stop"], env=env, check=True, timeout=20)


def wait_for_coordinator(port, root, host="127.0.0.1"):
    endpoint = f"http://{host}:{port}"
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        try:
            info = fetch(endpoint + "/v1/info")
            if info["nodeVersion"]["version"] != "484":
                raise RuntimeError("Expected an original Trino 484 server")
            if not info["starting"]:
                return endpoint
        except OSError:
            pass
        time.sleep(1)
    raise TimeoutError(f"Coordinator did not start. See {root / 'data/var/log'}")


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as artifact:
        for block in iter(lambda: artifact.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def initialize_catalog(path):
    # Trino 的 JDBC Catalog 不创建底层表。初始化 Iceberg JdbcCatalog V0 使用的两张表。
    with ExitStack() as stack:
        database = sqlite3.connect(path)
        stack.callback(database.close)
        database.executescript("""
            CREATE TABLE iceberg_tables (
                catalog_name VARCHAR(255) NOT NULL,
                table_namespace VARCHAR(255) NOT NULL,
                table_name VARCHAR(255) NOT NULL,
                metadata_location VARCHAR(1000),
                previous_metadata_location VARCHAR(1000),
                PRIMARY KEY (catalog_name, table_namespace, table_name)
            );
            CREATE TABLE iceberg_namespace_properties (
                catalog_name VARCHAR(255) NOT NULL,
                namespace VARCHAR(255) NOT NULL,
                property_key VARCHAR(255) NOT NULL,
                property_value VARCHAR(1000),
                PRIMARY KEY (catalog_name, namespace, property_key)
            );
        """)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trino-server", type=Path, required=True, help="已解压的 trino-server-484")
    parser.add_argument("--worker", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True, help="尚未创建的目录，用于配置、日志和差分结果")
    parser.add_argument("--position-delete", action="store_true", help="额外验证 Java 写入的 Parquet 位置删除")
    parser.add_argument("--schema-evolution", action="store_true", help="验证旧文件与新文件混读及时间旅行")
    parser.add_argument("--identity-partitions", action="store_true", help="验证 BIGINT/VARCHAR identity 分区表")
    parser.add_argument("--native-hosts", nargs=3, metavar=("COORDINATOR", "WORKER_A", "WORKER_B"),
                        help="Coordinator 监听地址及两个可达的 Worker IPv4 地址")
    parser.add_argument("--worker-netns-pids", nargs=2, type=int, metavar=("PID_A", "PID_B"))
    args = parser.parse_args()
    server = args.trino_server.resolve()
    worker = args.worker.resolve()
    root = args.output_dir.resolve()
    launcher = server / "bin" / "launcher"
    plugin = server / "plugin" / "iceberg"
    if not os.access(launcher, os.X_OK) or not os.access(worker, os.X_OK):
        parser.error("需要可执行的 Trino launcher 与 XDuckDB Worker")
    if not list(plugin.glob("*trino-iceberg-484.jar")) or not list(plugin.glob("*sqlite-jdbc-*.jar")):
        parser.error("需要原版 484 Iceberg plugin，且其目录下需要公开 sqlite-jdbc JAR")
    if root.exists():
        parser.error("请选择尚未创建的输出目录")
    if args.worker_netns_pids and not args.native_hosts:
        parser.error("Worker network namespaces require --native-hosts")
    root.mkdir(parents=True)
    warehouse = root / "warehouse"
    warehouse.mkdir()
    initialize_catalog(root / "catalog.sqlite")
    catalog = (
        "connector.name=iceberg\niceberg.catalog.type=jdbc\niceberg.jdbc-catalog.catalog-name=fixture\n"
        "iceberg.jdbc-catalog.driver-class=org.sqlite.JDBC\n"
        f"iceberg.jdbc-catalog.connection-url=jdbc:sqlite:{root / 'catalog.sqlite'}\n"
        "iceberg.jdbc-catalog.default-warehouse-dir=local:///lake\niceberg.jdbc-catalog.schema-version=V0\n"
        f"fs.local.enabled=true\nlocal.location={warehouse}\n"
    )
    env = dict(os.environ, XDUCKDB_TRINO_SHARED_SECRET=secrets.token_urlsafe(32))
    native_hosts = args.native_hosts or ["127.0.0.1"]
    java_port, worker_a_port, worker_b_port, native_port, *native_worker_ports = choose_ports(
        ["127.0.0.1"] * 3 + [native_hosts[0]] * len(native_hosts))
    java_discovery = f"discovery.uri=http://127.0.0.1:{java_port}\n"
    scripts = Path(__file__).resolve().parent
    with ExitStack() as stack:
        for name, port, coordinator in [
            ("java-coordinator", java_port, True),
            ("java-a", worker_a_port, False),
            ("java-b", worker_b_port, False),
        ]:
            start_trino(stack, launcher, root / name, port, coordinator, java_discovery, catalog, env)
        start_trino(stack, launcher, root / "native-coordinator", native_port, True, "discovery.type=ANNOUNCE\n",
                    catalog, env, native_hosts[0])
        java = wait_for_coordinator(java_port, root / "java-coordinator")
        wait_for_coordinator(native_port, root / "native-coordinator", native_hosts[0])
        baseline = root / "java-fixture.json"
        subprocess.run([sys.executable, str(scripts / "verify.py"), "--endpoint", java, "--output", str(baseline)],
                       env=env, check=True, timeout=240)
        table = json.loads(baseline.read_text())["table"]
        suite = [sys.executable, str(scripts / "verify_projection_suite.py"),
                        "--worker", str(worker), "--warehouse", str(warehouse), "--coordinator-port", str(native_port),
                        "--environment", ENVIRONMENT, "--java-endpoint", java,
                        "--table", table, "--varchar-column", "label", "--output", str(root / "native-differential.json")]
        if args.position_delete:
            suite.append("--position-delete")
        if args.schema_evolution:
            suite.append("--schema-evolution")
        if args.identity_partitions:
            suite.append("--identity-partitions")
        if args.native_hosts:
            suite += ["--coordinator-host", native_hosts[0], "--native-endpoints",
                      *[f"{host}:{port}" for host, port in zip(native_hosts[1:], native_worker_ports)]]
        if args.worker_netns_pids:
            suite += ["--worker-netns-pids", *map(str, args.worker_netns_pids)]
        subprocess.run(suite, env=env, check=True, timeout=360)
    identity = {"trino": "484", "worker_sha256": sha256(worker),
                "files": {name: sha256(root / name) for name in ("java-fixture.json", "native-differential.json")}}
    (root / "identity.json").write_text(json.dumps(identity, indent=2) + "\n")


if __name__ == "__main__":
    main()
