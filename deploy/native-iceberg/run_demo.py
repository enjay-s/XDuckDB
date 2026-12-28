"""用隔离的 Compose 项目验证原版 Trino 与两个 XDuckDB Worker。"""

import argparse
import base64
from collections import Counter
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import time
import traceback

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "java-reference"))
from run_local_iceberg import sha256
from run_tpch_iceberg import TRINO_484, make_fixture, run_cases, source_queries, verify_fixture, write_json
from verify import execute, fetch
from verify_native_scan import run_expected_failure, run_query
from verify_projection_suite import (
    verify_iceberg_boolean,
    verify_limits,
    verify_set_operations,
    verify_union_aggregations,
    wait_for_worker_nodes,
)


NATIVE_WORKERS = ("native-a", "native-b")
DIAGNOSTIC_COMMAND_TIMEOUT_SECONDS = 30
COMPOSE_LOG_TAIL_LINES = 4000
SENSITIVE_ENV_PATTERN = re.compile(r"(?:SECRET|TOKEN|PASSWORD|CREDENTIAL|PRIVATE_KEY)", re.IGNORECASE)
JWT_PATTERN = re.compile(r"eyJ[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+")
REDACTION_HANDSHAKE_PREFIX = "@@XDUCKDB_REDACTION_HANDSHAKE_V1@@"
# 第三方 Catalog 可能直接把 JDBC 口令等属性写进启动日志。按“敏感键 + 分隔符 + 值”
# 兜底脱敏，不能只依赖 Runner 自己生成的环境变量。
SECRET_ASSIGNMENT_PATTERN = re.compile(
    r"(?P<key>[A-Z0-9_.:-]*(?:PASSWORD|PASSWD|SECRET|TOKEN|CREDENTIAL|PRIVATE_KEY)"
    r"[A-Z0-9_.:-]*(?:\s*[=:]\s*))(?P<value>[^\s,;}&\]\"']+)",
    re.IGNORECASE,
)
REDACTED_SECRET_PLACEHOLDER = "[REDACTED_SECRET]"


def wait_for_coordinator(endpoint):
    """轮询 Coordinator 就绪端点，直到可服务或超过截止时间。"""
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


def diagnostic_timestamp():
    """返回诊断证据使用的 UTC ISO 时间。"""
    return datetime.now(timezone.utc).isoformat()


def redact_diagnostic_text(text, env, extra_values=()):
    """移除诊断输出中的敏感环境变量、运行时密钥和常见 JWT。

    ``extra_values`` 用于外层日志过滤器接收 Runner 启动后才生成的密钥。
    所有密钥替换先按长度降序执行，避免较短前缀先破坏较长密钥。
    """
    redacted = JWT_PATTERN.sub("[REDACTED_JWT]", text)
    secret_values = []
    for key, value in env.items():
        if not SENSITIVE_ENV_PATTERN.search(key):
            continue
        if isinstance(value, str) and value:
            secret_values.append(value)
    secret_values.extend(value for value in extra_values if isinstance(value, str) and value)
    for value in sorted(set(secret_values), key=len, reverse=True):
        redacted = redacted.replace(value, "[REDACTED_SECRET]")
    return redact_secret_assignments(redacted)


def redact_secret_assignments(text):
    """替换键值对日志中的敏感值，保留属性名和非敏感配置。"""

    def replace_match(match):
        """在日志或配置中替换匹配项，供脱敏或测试夹具使用。"""
        value = match.group("value")
        if value == REDACTED_SECRET_PLACEHOLDER or value.startswith("[REDACTED"):
            return match.group(0)
        return match.group("key") + REDACTED_SECRET_PLACEHOLDER

    return SECRET_ASSIGNMENT_PATTERN.sub(replace_match, text)


def redaction_handshake_line(secrets):
    """构造只在 Runner 与外层过滤器之间传递的密钥握手行。"""
    payload = json.dumps({"secrets": list(secrets)}, separators=(",", ":")).encode("utf-8")
    encoded = base64.urlsafe_b64encode(payload).decode("ascii").rstrip("=")
    return f"{REDACTION_HANDSHAKE_PREFIX}{encoded}"


def parse_redaction_handshake(line):
    """解析握手行并返回密钥列表；普通日志或无效握手返回 ``None``。"""
    if not line.startswith(REDACTION_HANDSHAKE_PREFIX):
        return None
    encoded = line[len(REDACTION_HANDSHAKE_PREFIX):].strip()
    padding = "=" * (-len(encoded) % 4)
    try:
        payload = json.loads(base64.urlsafe_b64decode(encoded + padding))
    except (ValueError, json.JSONDecodeError):
        return []
    secrets = payload.get("secrets") if isinstance(payload, dict) else None
    if not isinstance(secrets, list):
        return []
    return [value for value in secrets if isinstance(value, str) and value]


def redact_stream(source=None, target=None):
    """按行过滤合并后的 Runner 和子进程日志。

    过滤器先消费密钥握手，再处理后续日志。握手行只输出脱敏标记，避免把
    编码后的密钥集合写入 ``run.log`` 或 GitHub Actions 日志。
    """
    source = source or sys.stdin
    target = target or sys.stdout
    dynamic_secrets = []
    for line in source:
        handshake_secrets = parse_redaction_handshake(line)
        if handshake_secrets is not None:
            dynamic_secrets.extend(handshake_secrets)
            ending = "\n" if line.endswith("\n") else ""
            target.write(f"[REDACTED_REDACTION_HANDSHAKE]{ending}")
            continue
        target.write(redact_diagnostic_text(line, os.environ, dynamic_secrets))


def write_diagnostic_command(diagnostics_dir, filename, command, env, timeout, extra_values=()):
    """执行一条有界诊断命令并保存脱敏后的完整输出。

    诊断采集不能覆盖原始业务异常，因此命令缺失、超时或非零退出都只写入证据文件。
    ``extra_values`` 显式传入本次运行生成的密钥，避免只依赖环境变量命名规则。
    """
    path = diagnostics_dir / filename
    lines = [
        f"captured_at: {diagnostic_timestamp()}",
        f"command: {' '.join(command)}",
    ]
    try:
        result = subprocess.run(
            command,
            env=env,
            text=True,
            capture_output=True,
            timeout=timeout,
            check=False,
        )
        lines.extend([
            f"exit_code: {result.returncode}",
            "--- stdout ---",
            redact_diagnostic_text(result.stdout, env, extra_values),
            "--- stderr ---",
            redact_diagnostic_text(result.stderr, env, extra_values),
        ])
    except (OSError, subprocess.SubprocessError) as error:
        lines.append(
            "diagnostic_command_error: "
            f"{type(error).__name__}: {redact_diagnostic_text(str(error), env, extra_values)}"
        )
    path.write_text("\n".join(lines).rstrip() + "\n", encoding="utf-8")


def collect_compose_diagnostics(compose, env, diagnostics_dir, extra_values=()):
    """在 Compose 清理前收集状态、镜像和容器日志。"""
    diagnostics_dir.mkdir(parents=True, exist_ok=True)
    write_diagnostic_command(
        diagnostics_dir,
        "compose-ps.txt",
        [*compose, "ps", "--all"],
        env,
        DIAGNOSTIC_COMMAND_TIMEOUT_SECONDS,
        extra_values,
    )
    write_diagnostic_command(
        diagnostics_dir,
        "compose-images.txt",
        [*compose, "images", "--format", "json"],
        env,
        DIAGNOSTIC_COMMAND_TIMEOUT_SECONDS,
        extra_values,
    )
    write_diagnostic_command(
        diagnostics_dir,
        "compose-logs.log",
        [*compose, "logs", "--no-color", f"--tail={COMPOSE_LOG_TAIL_LINES}"],
        env,
        min(90, DIAGNOSTIC_COMMAND_TIMEOUT_SECONDS * 3),
        extra_values,
    )
    if compose and Path(compose[0]).name == "docker":
        write_diagnostic_command(
            diagnostics_dir,
            "docker-info.txt",
            [compose[0], "info"],
            env,
            DIAGNOSTIC_COMMAND_TIMEOUT_SECONDS,
            extra_values,
        )


def collect_failure_diagnostics(compose, env, diagnostics_dir, stage, error, extra_values=()):
    """保存失败阶段、堆栈和 Compose 现场；诊断错误不掩盖原始异常。

    ``extra_values`` 覆盖 Runner 本次生成、可能出现在异常或容器日志中的密钥。
    """
    try:
        diagnostics_dir.mkdir(parents=True, exist_ok=True)
        failure = {
            "captured_at": diagnostic_timestamp(),
            "stage": stage,
            "error_type": type(error).__name__,
            "error": redact_diagnostic_text(str(error), env, extra_values),
        }
        (diagnostics_dir / "failure.json").write_text(
            json.dumps(failure, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )
        traceback_text = "".join(
            traceback.format_exception(type(error), error, error.__traceback__)
        )
        traceback_text = redact_diagnostic_text(traceback_text, env, extra_values)
        (diagnostics_dir / "traceback.txt").write_text(
            traceback_text,
            encoding="utf-8",
        )
        collect_compose_diagnostics(compose, env, diagnostics_dir, extra_values)
    except Exception as diagnostic_error:
        print(
            "native-compose diagnostics collection failed: "
            f"{type(diagnostic_error).__name__}: {diagnostic_error}",
            file=sys.stderr,
        )


def read_worker_artifacts(compose, env, *, nodes=NATIVE_WORKERS, require_matching=True):
    """核对容器的线程配置、实际运行的镜像、进程和映射的 DuckDB 库。"""
    command = r"""
        mapped=$(awk '$6 ~ /\/libduckdb\.so(\.[0-9]+)*$/ {print $5, $6, $7}' /proc/1/maps | sort -u)
        set -- $mapped
        [ "$#" -eq 2 ]
        [ "$(stat -Lc %i "$2")" = "$1" ]
        sha256sum /proc/1/exe "$2"
        printf '%s\n' "$XDUCKDB_DUCKDB_THREADS" "$XDUCKDB_COMPUTE_THREADS"
    """
    expected_threads = [env.get(key) or "2" for key in ("XDUCKDB_DUCKDB_THREADS", "XDUCKDB_COMPUTE_THREADS")]
    runtime = {}
    for node in nodes:
        images = json.loads(subprocess.check_output(
            [*compose, "images", "--format", "json", node], env=env, text=True, timeout=15))
        if len(images) != 1 or not re.fullmatch(r"sha256:[0-9a-f]{64}", images[0].get("ID", "")):
            raise RuntimeError(f"{node}: could not identify its Compose image")
        output = subprocess.check_output(
            [*compose, "exec", "-T", node, "sh", "-ec", command], env=env, text=True, timeout=30)
        lines = output.splitlines()
        digests = [line.split(maxsplit=1)[0] for line in lines[:2] if line.strip()]
        if len(digests) != 2 or not all(re.fullmatch(r"[0-9a-f]{64}", digest) for digest in digests):
            raise RuntimeError(f"{node}: invalid Worker artifact digests")
        if lines[2:] != expected_threads:
            raise RuntimeError(f"{node}: unexpected DuckDB or compute thread configuration")
        runtime[node] = {"image_id": images[0]["ID"], "worker_sha256": digests[0], "duckdb_library_sha256": digests[1]}
    if require_matching and len({tuple(artifact.items()) for artifact in runtime.values()}) != 1:
        raise RuntimeError("The two running Workers use different artifacts")
    return runtime


def verify(java, native):
    """运行验证流程并核对结果、路由、制品或生命周期状态。"""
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
    endpoints = {node: f"http://{address}:8080" for node, address in addresses.items()}
    limits = verify_limits(java, native, source, endpoints)
    unions = verify_union_aggregations(java, native, source, endpoints)
    sets = verify_set_operations(java, native, source, endpoints)
    boolean = verify_iceberg_boolean(java, native, "lake.demo", "orders", endpoints)
    denied = run_expected_failure(native, f"INSERT INTO {table} VALUES (99, 99)", "PERMISSION_DENIED")
    _, after = execute(java, snapshot_query)
    if after != before:
        raise RuntimeError("Read-only verification changed the Iceberg snapshot")
    return {"snapshot_id": snapshot_id, "source_files": [row[0] for row in files],
            "java_query_id": java_id, "write_denied": denied, "native": result,
            "limits": limits, "union_aggregations": unions, "set_operations": sets, "iceberg_boolean": boolean}


def verify_shutdown(compose, env, endpoint):
    """验证 SIGTERM 后的排空、状态转换和退出行为。"""
    workers = NATIVE_WORKERS
    observed = set()
    # 保留第二台 Worker，避免验证查询因活跃节点数为零而在 Coordinator 排队。
    with subprocess.Popen([*compose, "stop", workers[0]], env=env) as stopping:
        try:
            deadline = time.monotonic() + 20
            while stopping.poll() is None and time.monotonic() < deadline and workers[0] not in observed:
                _, rows = execute(endpoint, "SELECT node_id FROM system.runtime.nodes WHERE state = 'shutting_down'",
                                  "query_max_run_time=5s")
                observed.update(row[0] for row in rows)
                if workers[0] not in observed:
                    time.sleep(0.25)
            if stopping.wait(timeout=65) != 0:
                raise RuntimeError("Compose could not stop the Native Workers")
        finally:
            if stopping.poll() is None:
                stopping.kill()
    subprocess.run([*compose, "stop", workers[1]], env=env, check=True, timeout=65)
    containers = subprocess.check_output(
        [*compose, "ps", "--all", "--format", "{{.Service}} {{.ExitCode}}", *workers], env=env, text=True)
    return {
        "coordinator_observed": sorted(observed),
        "exit_codes": {name: int(code) for name, code in map(str.split, containers.splitlines())},
    }


def main():
    """解析 Compose 项目、镜像、输出目录和脱敏选项，运行双 Worker 演示、诊断归档与收尾检查。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--compose", nargs="+", default=["docker", "compose"], help="Compose CLI 命令")
    parser.add_argument("--build-jobs", type=int, choices=range(1, 21), default=2)
    parser.add_argument("--skip-build", action="store_true", help="复用已构建的 XDuckDB 镜像")
    parser.add_argument("--trino-source", type=Path, help="用含 484 提交的公开 Trino 仓库运行全部 TPC-H 查询")
    parser.add_argument("--source-schema", choices=("tiny", "sf1"), help="TPC-H 数据规模，默认 sf1")
    args = parser.parse_args()
    if args.source_schema and not args.trino_source:
        parser.error("--source-schema 需要同时指定 --trino-source")
    source_schema = args.source_schema or "sf1"
    scale = "0.01" if source_schema == "tiny" else "1"
    queries = list(source_queries(TRINO_484, args.trino_source.resolve(), scale)) if args.trino_source else []
    root = args.output_dir.resolve()
    # CI 会预先创建 diagnostics 目录，本地排障也可能复用同一输出目录。
    root.mkdir(parents=True, exist_ok=True)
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
    runtime_secrets = (
        env["XDUCKDB_TRINO_SHARED_SECRET"],
        reader,
        writer,
    )
    # 只有显式接入外层日志过滤器的 CI 管道才发送握手。握手必须早于 Compose
    # 构建和任何子进程输出；外层过滤器继承同一 CI 环境，但无法直接看到这里
    # 新生成的三个运行时密钥。直接运行 Runner 时不输出编码后的密钥集合。
    if os.environ.get("XDUCKDB_REDACTION_HANDSHAKE") == "1":
        print(
            redaction_handshake_line([
                *runtime_secrets,
            ]),
            file=sys.stderr,
            flush=True,
        )
    compose = [*args.compose, "-p", project, "-f", str(Path(__file__).with_name("compose.yaml").resolve())]
    diagnostics_dir = root / "diagnostics"
    verified = False
    stage = "prepare"
    try:
        if not args.skip_build:
            stage = "docker compose build native-a"
            subprocess.run([*compose, "build", "native-a"], env=env, check=True)
        stage = "docker compose up"
        subprocess.run([*compose, "up", "-d", "--no-build"], env=env, check=True)
        java_endpoint = f"http://127.0.0.1:{java_port}"
        native_endpoint = f"http://127.0.0.1:{native_port}"
        stage = "wait for coordinator"
        wait_for_coordinator(java_endpoint)
        wait_for_coordinator(native_endpoint)
        stage = "wait for native worker nodes"
        wait_for_worker_nodes(native_endpoint, set(NATIVE_WORKERS), settle=6)
        stage = "read worker artifacts"
        runtime = read_worker_artifacts(compose, env)
        write_json(root / "worker-runtime.json", runtime)
        stage = "verify join and operator semantics"
        result = verify(java_endpoint, native_endpoint)
        stage = "read compose images"
        images = subprocess.check_output([*compose, "images", "--format", "json"], env=env, text=True)
        result["images"] = json.loads(images)
        result["worker_runtime"] = runtime
        if queries:
            stage = "make TPC-H fixture"
            fixture = make_fixture(java_endpoint, source_schema)
            write_json(root / "fixture.json", fixture)
            stage = "run TPC-H cases"
            # Compose 的 Java 参考端由唯一的 Coordinator 执行数据片段，节点 ID 随容器生成。
            _, nodes = execute(java_endpoint, "SELECT node_id, coordinator FROM system.runtime.nodes WHERE state = 'active'")
            if len(nodes) != 1 or nodes[0][1] is not True or not nodes[0][0] or nodes[0][0] in NATIVE_WORKERS:
                raise RuntimeError("Expected one active Java reference coordinator")
            outcomes = run_cases(java_endpoint, native_endpoint, queries, root, java_nodes={nodes[0][0]})
            stage = "verify TPC-H snapshot readback"
            verify_fixture(java_endpoint, fixture, evidence_path=root / "snapshot-readback.json")
            result["tpch"] = {
                "trino_commit": TRINO_484, "scale": scale, "java_node": nodes[0][0], "counts": dict(outcomes),
                "sha256": {name: sha256(root / name)
                           for name in ("fixture.json", "cases.jsonl", "snapshot-readback.json")},
            }
        stage = "reread worker artifacts"
        if read_worker_artifacts(compose, env) != runtime:
            raise RuntimeError("Running Worker artifacts changed during the Compose comparison")
        stage = "verify worker shutdown"
        result["shutdown"] = verify_shutdown(compose, env, native_endpoint)
        write_json(root / "result.json", result)
        if result["shutdown"] != {"coordinator_observed": ["native-a"],
                                  "exit_codes": {"native-a": 0, "native-b": 0}}:
            raise RuntimeError(f"Native Worker shutdown failed: {result['shutdown']}")
        print(f"{result['native']['query_id']}: three stages, six Native Tasks and six Java-matched rows")
        print(f"{len(result['limits'])} 条 LIMIT 和 {len(result['union_aggregations'])} 条 UNION ALL 与 Java 一致")
        print(f"{len(result['set_operations'])} 条集合运算与 Java 一致")
        if queries and outcomes["PASS"] != len(queries):
            raise RuntimeError(f"TPC-H comparison failed: {dict(outcomes)}")
        verified = True
    except Exception as error:
        collect_failure_diagnostics(
            compose, env, diagnostics_dir, stage, error, runtime_secrets
        )
        raise
    finally:
        stage = "docker compose down"
        try:
            subprocess.run([*compose, "down", "--volumes"], env=env, check=True, timeout=90)
        except (OSError, subprocess.SubprocessError) as error:
            # 查询已经失败时，保留原异常并记录清理失败，便于按项目恢复。
            print(f"{project}: Compose down --volumes 失败 ({type(error).__name__})", file=sys.stderr)
            if verified:
                raise
        finally:
            s3_config.unlink()


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "--redact-stream":
        redact_stream()
    else:
        main()
