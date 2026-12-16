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
from tempfile import TemporaryDirectory
import time

from verify import fetch


ENVIRONMENT = "xduckdb_fixture"


# 同一进程会先选择 Trino/Worker 端口，再选择 SeaweedFS 的一组端口。
# 低端口候选范围有限，跨调用必须共享预留集合，避免两次都从 20000 开始而撞端口。
RESERVED_PORTS = set()


def choose_ports(hosts, reserved_ports=None):
    """选择一组当前可用且避开常见出站临时端口段的端口。

    SeaweedFS 4.57 会警告 32768 及以上的 gRPC 端口可能被出站连接提前占用。
    测试端口统一从 20000 到 32767 中选择，避免取号 socket 释放后、
    服务进程绑定前被临时出站连接抢占。

    ``reserved_ports`` 用于在同一进程的多次选号之间传递已分配端口。
    默认使用模块级集合，保证主流程中 Trino 与 SeaweedFS 不会重复选到同一端口。
    """
    low_port_start = 20000
    low_port_end = 32767
    if reserved_ports is None:
        reserved_ports = RESERVED_PORTS
    selected = []
    with ExitStack() as stack:
        for host in hosts:
            for candidate in range(low_port_start, low_port_end + 1):
                if candidate in selected or candidate in reserved_ports:
                    continue
                listener = socket.socket()
                try:
                    listener.bind((host, candidate))
                except OSError:
                    listener.close()
                    continue
                stack.enter_context(listener)
                selected.append(candidate)
                break
            else:
                raise RuntimeError(f"无法在 {low_port_start}-{low_port_end} 范围内为 {host} 分配测试端口")
    reserved_ports.update(selected)
    return selected


def log_tail_text(log_path, max_lines=120, max_bytes=16384):
    """读取有限日志尾部，供启动超时和失败诊断直接嵌入异常信息。"""
    try:
        log_text = log_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""
    tail = "\n".join(log_text.splitlines()[-max_lines:])
    if len(tail.encode("utf-8", errors="replace")) > max_bytes:
        tail = tail.encode("utf-8", errors="replace")[-max_bytes:].decode("utf-8", errors="replace")
    return tail


def object_store_failure_message(log_path, service):
    """汇总 SeaweedFS 启动失败状态和有限日志尾部，避免 Action 只看到抽象超时。"""
    if service.poll() is not None:
        state = f"SeaweedFS 在就绪前退出，退出码 {service.returncode}"
    else:
        state = "SeaweedFS 在 30 秒内未报告 Iceberg ready"

    tail = log_tail_text(log_path)
    if tail:
        return f"{state}。object-store.log 尾部:\n{tail}"
    return f"{state}。object-store.log 为空或不可读: {log_path}"


def make_tls_fixture(root, hosts):
    # 测试证书仅保存在本次运行的私有临时目录。
    """生成临时 CA、服务证书和私钥，用于受控 HTTPS 验证。"""
    ca = root / "ca.pem"
    ca_key = root / "ca.key"
    config = root / "openssl.cnf"
    config.write_text("[req]\ndistinguished_name = dn\n[dn]\n")

    def openssl(*args):
        """运行一条 OpenSSL 命令并在失败时抛出包含参数和退出状态的错误。"""
        subprocess.run(["openssl", *map(str, args)], check=True, capture_output=True)

    openssl("req", "-config", config, "-new", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", 1,
            "-subj", "/CN=XDuckDB Fixture CA", "-keyout", ca_key, "-out", ca,
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign")
    for name, host in zip(("coordinator", "native-a", "native-b"), hosts):
        key = root / f"{name}.key"
        csr = root / f"{name}.csr"
        cert = root / f"{name}.pem"
        extensions = root / "extensions.cnf"
        extensions.write_text(f"subjectAltName=IP:{host}\nextendedKeyUsage=serverAuth\n")
        openssl("req", "-config", config, "-new", "-newkey", "rsa:2048", "-nodes", "-subj", f"/CN={name}",
                "-keyout", key, "-out", csr)
        openssl("x509", "-req", "-in", csr, "-CA", ca, "-CAkey", ca_key, "-CAcreateserial",
                "-days", 1, "-extfile", extensions, "-out", cert)
    (root / "server.pem").write_bytes((root / "coordinator.key").read_bytes() +
                                      (root / "coordinator.pem").read_bytes())
    return ca


def start_trino(stack, launcher, root, port, coordinator, discovery, catalog, env, host="127.0.0.1", tls=None,
                read_only=False, worker_loss=False, extra_catalogs=None, *, heap_mib=1024, spill_directory=None):
    """启动 Trino 进程并把停止回调注册到调用方的资源栈。"""
    etc = root / "etc"
    (etc / "catalog").mkdir(parents=True)
    (etc / "catalog" / "lake.properties").write_text(catalog)
    for name, properties in (extra_catalogs or {}).items():
        (etc / "catalog" / f"{name}.properties").write_text(properties)
    if read_only:
        (etc / "access-control.properties").write_text("access-control.name=read-only\n")
    (etc / "node.properties").write_text(
        f"node.id={root.name}\nnode.environment={ENVIRONMENT}\nnode.data-dir={root / 'data'}\n"
        f"node.bind-ip={host}\nnode.internal-address={host}\n"
    )
    (etc / "jvm.config").write_text(f"-Xmx{heap_mib}m\n-XX:ActiveProcessorCount=2\n--add-modules=jdk.incubator.vector\n")
    http = f"http-server.http.port={port}\n"
    if tls:
        http = (
            f"http-server.http.enabled=false\nhttp-server.https.enabled=true\nhttp-server.https.port={port}\n"
            f"http-server.https.keystore.path={tls / 'server.pem'}\n"
            f"internal-communication.https.required=true\ninternal-communication.https.truststore.path={tls / 'ca.pem'}\n"
        )
    spill = ""
    if spill_directory is not None:
        spill_directory.mkdir(parents=True, mode=0o700)
        spill = f"spill-enabled=true\nspiller-spill-path={spill_directory}\n"
    (etc / "config.properties").write_text(
        f"coordinator={str(coordinator).lower()}\n" + http +
        "node-scheduler.include-coordinator=false\nretry-policy=NONE\nenable-dynamic-filtering=false\n"
        "exchange.compression-codec=NONE\nprotocol.spooling.enabled=false\n"
        "internal-communication.http2.enabled=false\n"
        "internal-communication.shared-secret=${ENV:XDUCKDB_TRINO_SHARED_SECRET}\n"
        + discovery + spill + ("query.remote-task.max-error-duration=10s\n" if worker_loss else "")
    )
    command = [str(launcher), "--etc-dir", str(etc)]
    subprocess.run(command + ["start"], env=env, check=True)

    def stop(exc_type, _exc, _traceback):
        """停止外部进程，优先优雅退出，超时后按合同强制终止。"""
        try:
            subprocess.run(command + ["stop"], env=env, check=True, timeout=20)
        except (OSError, subprocess.SubprocessError) as error:
            # 保留已抛出的查询异常，同时报告哪个 Trino 进程清理失败。
            if exc_type is None:
                raise
            print(f"{root.name}: Trino launcher stop 失败 ({type(error).__name__})", file=sys.stderr)

    stack.push(stop)


def wait_for_coordinator(endpoint, root, timeout_seconds=60):
    """轮询 Coordinator 就绪端点，直到可服务或超过截止时间。"""
    deadline = time.monotonic() + timeout_seconds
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
    log_path = root / "data" / "var" / "log" / "server.log"
    tail = log_tail_text(log_path)
    if tail:
        raise TimeoutError(f"Coordinator did not start at {endpoint}. {log_path} 尾部:\n{tail}")
    raise TimeoutError(f"Coordinator did not start at {endpoint}. See {log_path}")


def sha256(path):
    """分块计算文件 SHA256，避免把大文件一次性读入内存。"""
    digest = hashlib.sha256()
    with path.open("rb") as artifact:
        for block in iter(lambda: artifact.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def initialize_catalog(path):
    # Trino 的 JDBC Catalog 不创建底层表。初始化 Iceberg JdbcCatalog V0 使用的两张表。
    """通过 Trino SQL 初始化 Iceberg catalog、schema 和测试表。"""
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


def register_object_store_shutdown(stack, service, *, timeout=120):
    """等待本轮测试存储正常退出。超时后回收进程，并保留先发生的查询异常。"""
    # SeaweedFS mini 依次关闭客户端与存储服务。仅 volume 的 HTTP 阶段就有 30 秒正常等待和 60 秒强停等待。
    def stop(exc_type, _exc, _traceback):
        """停止外部进程，优先优雅退出，超时后按合同强制终止。"""
        try:
            code = service.poll()
            if code is not None:
                raise RuntimeError(f"SeaweedFS 在清理前退出，退出码 {code}")
            service.terminate()
            try:
                code = service.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                service.kill()
                try:
                    service.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    raise RuntimeError("SeaweedFS 收到 SIGKILL 后仍未退出") from None
                raise RuntimeError(f"SeaweedFS 在 {timeout} 秒内未正常停止，已用 SIGKILL 回收") from None
            if code != 0:
                raise RuntimeError(f"SeaweedFS 停止失败，退出码 {code}")
        except (OSError, RuntimeError) as error:
            if exc_type is None:
                raise
            print(f"SeaweedFS 清理失败，{error}", file=sys.stderr)

    stack.push(stop)


def object_store_ready(log_text):
    """判断对象存储日志是否出现可接受的 Iceberg readiness 证据。

    输入是本轮 ``object-store.log`` 的完整文本；函数不读取文件、不发起网络请求，
    也不抛异常。旧版 SeaweedFS 输出固定的 ``Iceberg service is ready``；4.57 输出
    表格化的 ``Iceberg ready <elapsed>``。``starting``、``not ready`` 或其他包含
    否定状态的行不能作为成功证据，避免启动失败被 readiness 轮询误判为可用。
    """
    if "Iceberg service is ready" in log_text:
        return True
    return any(
        line.strip().startswith("Iceberg")
        and not line.lstrip().lower().startswith(("iceberg not ready", "iceberg starting"))
        and "ready" in line.split()
        and "not" not in line.split()
        for line in log_text.splitlines()
    )


def start_object_store(stack, root, weed, host, env, httpfs):
    """启动对象存储进程并注册超时、终止和日志证据处理。"""
    bucket = "xduckdb-tables"
    region = "us-east-1"
    writer, reader = ({"accessKey": f"xduckdb-{role}", "secretKey": secrets.token_urlsafe(32)}
                      for role in ("writer", "reader"))
    private = Path(stack.enter_context(TemporaryDirectory(prefix="s3-auth-", dir=root)))
    config = private / "s3.json"
    config.write_text(json.dumps({"identities": [
        {"name": "writer", "credentials": [writer], "actions": ["Admin"]},
        {"name": "reader", "credentials": [reader], "actions": [f"Read:{bucket}", f"List:{bucket}"]},
    ]}))
    ports = choose_ports([host] * 11)
    master, master_grpc, volume, volume_grpc, filer, filer_grpc, s3, s3_grpc, iceberg, admin, admin_grpc = ports
    data = root / "object-store"
    data.mkdir()
    log_path = root / "object-store.log"
    log = stack.enter_context(log_path.open("w", encoding="utf-8"))
    service = subprocess.Popen(
        [str(weed), "mini", f"-dir={data}", f"-ip={host}", f"-ip.bind={host}",
         f"-master.port={master}", f"-master.port.grpc={master_grpc}", f"-volume.port={volume}",
         f"-volume.port.grpc={volume_grpc}", f"-filer.port={filer}", f"-filer.port.grpc={filer_grpc}",
         f"-s3.port={s3}", f"-s3.port.grpc={s3_grpc}", f"-s3.port.iceberg={iceberg}",
         f"-tableBucket={bucket}", f"-s3.config={config}", f"-admin.port={admin}", f"-admin.port.grpc={admin_grpc}",
         "-admin.ui=false", "-webdav=false"],
        stdout=log, stderr=subprocess.STDOUT,
    )

    register_object_store_shutdown(stack, service)
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline and service.poll() is None:
        if object_store_ready((root / "object-store.log").read_text()):
            break
        time.sleep(0.2)
    if service.poll() is not None or not object_store_ready(log_path.read_text(encoding="utf-8", errors="replace")):
        raise RuntimeError(object_store_failure_message(log_path, service))
    for key in ("AWS_SESSION_TOKEN", "AWS_SECURITY_TOKEN"):
        env.pop(key, None)
    env.update(AWS_ACCESS_KEY_ID=reader["accessKey"], AWS_SECRET_ACCESS_KEY=reader["secretKey"],
               AWS_REGION=region, XDUCKDB_HTTPFS_EXTENSION=str(httpfs),
               XDUCKDB_S3_ENDPOINT=f"{host}:{s3}", XDUCKDB_S3_PREFIX=f"s3://{bucket}/", XDUCKDB_S3_USE_SSL="false",
               XDUCKDB_CATALOG_ACCESS_KEY=writer["accessKey"], XDUCKDB_CATALOG_SECRET_KEY=writer["secretKey"])
    return (
        "connector.name=iceberg\niceberg.catalog.type=rest\niceberg.rest-catalog.security=SIGV4\n"
        f"iceberg.rest-catalog.uri=http://{host}:{iceberg}\niceberg.rest-catalog.warehouse=s3://{bucket}/\n"
        "iceberg.rest-catalog.vended-credentials-enabled=false\nfs.s3.enabled=true\n"
        f"s3.endpoint=http://{host}:{s3}\ns3.region={region}\ns3.path-style-access=true\n"
        "s3.aws-access-key=${ENV:XDUCKDB_CATALOG_ACCESS_KEY}\ns3.aws-secret-key=${ENV:XDUCKDB_CATALOG_SECRET_KEY}\n"
    )


def main():
    """解析 Trino、Worker、输出目录和故障注入参数，编排本地 Iceberg 差分并在结果或清理 Gate 失败时非零退出。"""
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
    parser.add_argument("--tls", action="store_true", help="验证内部 HTTPS 与独立 IP SAN，需 --native-hosts")
    parser.add_argument("--worker-loss", action="store_true", help="在隔离网络验证 Worker 掉线和重新注册")
    parser.add_argument("--seaweedfs", type=Path, help="公开 SeaweedFS 4.57 weed 二进制，启用 REST/S3 样本")
    parser.add_argument("--httpfs", type=Path, help="与 DuckDB v2.0.0 匹配的官方 httpfs 扩展")
    args = parser.parse_args()
    server = args.trino_server.resolve()
    worker = args.worker.resolve()
    root = args.output_dir.resolve()
    launcher = server / "bin" / "launcher"
    plugin = server / "plugin" / "iceberg"
    if not os.access(launcher, os.X_OK) or not os.access(worker, os.X_OK):
        parser.error("需要可执行的 Trino launcher 与 XDuckDB Worker")
    if not list(plugin.glob("*trino-iceberg-484.jar")):
        parser.error("需要原版 484 Iceberg plugin")
    if bool(args.seaweedfs) != bool(args.httpfs):
        parser.error("REST/S3 样本需要同时指定 --seaweedfs 和 --httpfs")
    if args.seaweedfs and (not os.access(args.seaweedfs, os.X_OK) or not args.httpfs.is_file()):
        parser.error("需要可执行的 weed 和有效 httpfs 扩展")
    if not args.seaweedfs and not list(plugin.glob("*sqlite-jdbc-*.jar")):
        parser.error("本地 JDBC Catalog 需要在 Iceberg plugin 目录下放置公开 sqlite-jdbc JAR")
    if root.exists():
        parser.error("请选择尚未创建的输出目录")
    if args.worker_netns_pids and not args.native_hosts:
        parser.error("Worker network namespaces require --native-hosts")
    if args.tls and not args.native_hosts:
        parser.error("TLS fixture requires --native-hosts")
    if args.worker_loss and not args.worker_netns_pids:
        parser.error("Worker loss fixture requires run_network_iceberg.sh")
    root.mkdir(parents=True)
    warehouse = root / "warehouse"
    warehouse.mkdir()
    env = dict(os.environ, XDUCKDB_TRINO_SHARED_SECRET=secrets.token_urlsafe(32))
    for key in ("XDUCKDB_S3_PREFIX", "XDUCKDB_S3_ENDPOINT", "XDUCKDB_S3_USE_SSL", "XDUCKDB_HTTPFS_EXTENSION"):
        env.pop(key, None)
    native_hosts = args.native_hosts or ["127.0.0.1"]
    java_port, worker_a_port, worker_b_port, native_port, *native_worker_ports = choose_ports(
        ["127.0.0.1"] * 3 + [native_hosts[0]] * len(native_hosts))
    java_discovery = f"discovery.uri=http://127.0.0.1:{java_port}\n"
    scripts = Path(__file__).resolve().parent
    with ExitStack() as stack:
        if args.seaweedfs:
            catalog = start_object_store(stack, root, args.seaweedfs.resolve(), native_hosts[0], env, args.httpfs.resolve())
        else:
            initialize_catalog(root / "catalog.sqlite")
            catalog = (
                "connector.name=iceberg\niceberg.catalog.type=jdbc\niceberg.jdbc-catalog.catalog-name=fixture\n"
                "iceberg.jdbc-catalog.driver-class=org.sqlite.JDBC\n"
                f"iceberg.jdbc-catalog.connection-url=jdbc:sqlite:{root / 'catalog.sqlite'}\n"
                "iceberg.jdbc-catalog.default-warehouse-dir=local:///lake\niceberg.jdbc-catalog.schema-version=V0\n"
                f"fs.local.enabled=true\nlocal.location={warehouse}\n"
            )
        tls = None
        if args.tls:
            tls = Path(stack.enter_context(TemporaryDirectory(prefix="tls-", dir=root)))
            os.environ["XDUCKDB_FIXTURE_CA"] = env["XDUCKDB_FIXTURE_CA"] = str(make_tls_fixture(tls, native_hosts))
        for name, port, coordinator in [
            ("java-coordinator", java_port, True),
            ("java-a", worker_a_port, False),
            ("java-b", worker_b_port, False),
        ]:
            start_trino(stack, launcher, root / name, port, coordinator, java_discovery, catalog, env)
        start_trino(stack, launcher, root / "native-coordinator", native_port, True, "discovery.type=ANNOUNCE\n",
                    catalog, env, native_hosts[0], tls, read_only=True, worker_loss=args.worker_loss)
        java = wait_for_coordinator(f"http://127.0.0.1:{java_port}", root / "java-coordinator")
        scheme = "https" if tls else "http"
        wait_for_coordinator(f"{scheme}://{native_hosts[0]}:{native_port}", root / "native-coordinator")
        baseline = root / "java-fixture.json"
        subprocess.run([sys.executable, str(scripts / "verify.py"), "--endpoint", java, "--output", str(baseline)],
                       env=env, check=True, timeout=240)
        table = json.loads(baseline.read_text())["table"]
        suite = [sys.executable, str(scripts / "verify_projection_suite.py"),
                        "--worker", str(worker), "--warehouse", str(warehouse), "--coordinator-port", str(native_port),
                        "--environment", ENVIRONMENT, "--java-endpoint", java,
                        "--table", table, "--varchar-column", "label", "--verify-read-only", "--ranking-window", "--plain-limit",
                        "--union-aggregation", "--iceberg-boolean",
                        "--output", str(root / "native-differential.json")]
        if args.seaweedfs:
            suite += ["--ascii-partition-paths", "--s3-prefix", env["XDUCKDB_S3_PREFIX"]]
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
        if tls:
            suite += ["--tls-fixture", str(tls)]
        if args.worker_loss:
            suite += ["--worker-loss-log", str(root / "native-coordinator/data/var/log/server.log")]
        subprocess.run(suite, env=env, check=True, timeout=360)
    identity = {"trino": "484", "worker_sha256": sha256(worker),
                "files": {name: sha256(root / name) for name in ("java-fixture.json", "native-differential.json")}}
    if args.seaweedfs:
        identity["seaweedfs_sha256"] = sha256(args.seaweedfs)
        identity["httpfs_sha256"] = sha256(args.httpfs)
    (root / "identity.json").write_text(json.dumps(identity, indent=2) + "\n")


if __name__ == "__main__":
    main()
