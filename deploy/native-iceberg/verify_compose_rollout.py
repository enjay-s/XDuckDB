"""在独立的 Compose 测试项目中演练 XDuckDB 逐台替换或回退。"""

import argparse
from contextlib import ExitStack
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import time

from run_demo import read_worker_artifacts, wait_for_coordinator

import run_tpch_iceberg as tpch
from verify_worker_rollout import (
    DRAIN_SECONDS, GRACE_SECONDS, HOST, NODES, ParquetReadGate, check_snapshots,
    exercise_rollout, prepare_rollout, s3_read_endpoint,
)


STORAGE = "172.29.84.13"
GATEWAY = "172.29.84.1"
WORKER_HOSTS = {node: f"172.29.84.{index}" for index, node in enumerate(NODES, 11)}
WORKERS = {node: f"http://{host}:8080" for node, host in WORKER_HOSTS.items()}
STOP_SECONDS = DRAIN_SECONDS + GRACE_SECONDS + 15
TRINO_IMAGE = "trinodb/trino:484@sha256:0d22d9d4333a49dbb3194118d9a14e6726ed90f7eb76afdfe883df90a8b6ece1"
SEAWEEDFS_IMAGE = (
    "chrislusf/seaweedfs:4.57@sha256:ac75168c58bd25cb9a01ae7e41647373c53a20894ed5696f3aa2d17f12a29e6f"
)


def image_id(image, env):
    """从 Compose 或 Docker 身份文件读取镜像 ID。"""
    return subprocess.check_output(
        ["docker", "image", "inspect", "--format", "{{.Id}}", image], env=env, text=True, timeout=15,
    ).strip()


def stop_exit_codes(compose, env, nodes):
    """核对容器停止退出码是否符合优雅停机合同。"""
    states = subprocess.check_output(
        [*compose, "ps", "--all", "--format", "{{.Service}} {{.State}} {{.ExitCode}}", *nodes],
        env=env, text=True, timeout=15,
    ).splitlines()
    result = {}
    for line in states:
        node, state, code = line.split()
        if state != "exited" or node in result:
            raise RuntimeError(f"{node}: Compose 容器缺少唯一的退出状态")
        result[node] = int(code)
    if set(result) != set(nodes):
        raise RuntimeError("Compose 容器退出记录与目标 Worker 不符")
    return result


def run_rollout(compose, env, root, java, native, images, identities, args, sql):
    """执行 Compose 换版、健康检查和回退验证。"""
    started = time.monotonic()
    actual = {}
    with (root / "timeline.jsonl").open("x", buffering=1) as timeline, ExitStack() as stack:
        def record(phase, **fields):
            """记录一次命令、状态或证据到结构化结果文件。"""
            event = {"phase": phase, "at": datetime.now(timezone.utc).isoformat(),
                     "elapsed_seconds": round(time.monotonic() - started, 3), **fields}
            timeline.write(json.dumps(event, ensure_ascii=False) + "\n")
            print(phase, fields.get("query_id", ""), flush=True)

        # 创建 Compose bridge 后将代理绑定在本项目的网关地址。
        subprocess.run([*compose, "up", "-d", "--no-build", "--pull", "never",
                        "storage", "java-reference", "coordinator"], env=env, check=True, timeout=120)
        wait_for_coordinator(java)
        wait_for_coordinator(native)
        gates = {node: ParquetReadGate() for node in NODES}
        for node, gate in gates.items():
            env[f"ROLLOUT_S3_{node[-1].upper()}"] = stack.enter_context(
                s3_read_endpoint(8333, gate, bind_host=GATEWAY, upstream_host=STORAGE))
        fixture, copies, reference, drain_sql = prepare_rollout(java, args.source_schema, sql, root, record)
        tpch.write_json(root / "drain-queries.json", drain_sql)

        def start(node, generation):
            """启动受控进程或 HTTP 服务，并返回访问端点。"""
            env[f"ROLLOUT_IMAGE_{node[-1].upper()}"] = images[generation]
            subprocess.run([*compose, "up", "-d", "--no-deps", "--no-build", "--pull", "never",
                            "--force-recreate", node], env=env, check=True, timeout=60)
            runtime = read_worker_artifacts(compose, env, nodes=(node,))[node]
            if runtime["image_id"] != identities[generation]:
                raise RuntimeError(f"{node}: 容器实际镜像与计划不符")
            if runtime["duckdb_library_sha256"] != args.duckdb_library_sha256:
                raise RuntimeError(f"{node}: 实际加载的 DuckDB 库与计划不符")
            actual[node] = runtime
            record("worker_started", node=node, generation=generation, address=WORKERS[node], **runtime)

        def stop(node):
            # stop 子进程等待容器退出，可在 Coordinator 摘除期间轮询。
            """停止外部进程，优先优雅退出，超时后按合同强制终止。"""
            stopping = subprocess.Popen([*compose, "stop", node], env=env)

            def close_cli():
                """关闭 CLI 客户端持有的连接或资源。"""
                if stopping.poll() is None:
                    stopping.kill()
                    stopping.wait(timeout=5)

            stack.callback(close_cli)

            def exited():
                """判断被监控进程是否已经退出。"""
                if stopping.wait(timeout=STOP_SECONDS + 10) != 0:
                    raise RuntimeError(f"{node}: Compose stop 失败")
                return stop_exit_codes(compose, env, (node,))[node]

            return stopping, exited

        for node in NODES:
            start(node, 0)
        old_exits = exercise_rollout(native, WORKERS, gates, reference, sql, drain_sql, start, stop, record)
        check_snapshots(java, fixture, copies, record)
        if read_worker_artifacts(compose, env) != actual:
            raise RuntimeError("双新版本查询后的运行制品与替换时不符")
        subprocess.run([*compose, "stop", *NODES], env=env, check=True, timeout=STOP_SECONDS + 10)
        new_exits = stop_exit_codes(compose, env, NODES)
        if new_exits != dict.fromkeys(NODES, 0):
            raise RuntimeError(f"替代容器退出异常: {new_exits}")
        return {"native_queries": 7, "old_worker_exit_codes": old_exits,
                "new_worker_exit_codes": new_exits, "final_runtime": actual}


def main():
    """解析 Compose 项目和滚动阶段，验证 Worker 替换、排空、回退及查询连续性并写出结构化结果。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trino-source", type=Path, required=True, help="包含官方 484 的公开 Trino 源码仓")
    parser.add_argument("--old-image", required=True, help="初始本地 Worker 镜像")
    parser.add_argument("--image", required=True, help="替换用本地 Worker 镜像")
    parser.add_argument("--duckdb-library-sha256", required=True, help="两版运行镜像中的 DuckDB 动态库指纹")
    parser.add_argument("--compose", nargs="+", default=["docker", "compose"], help="Compose CLI 命令")
    parser.add_argument("--trino-image", help="用于离线验证的本地原版 484 镜像名")
    parser.add_argument("--seaweedfs-image", help="用于离线验证的本地 SeaweedFS 4.57 镜像名")
    parser.add_argument("--source-schema", choices=("tiny", "sf1"), default="tiny", help="公开 TPC-H 数据量")
    parser.add_argument("--output-dir", type=Path, required=True, help="本轮尚未创建的私有输出目录")
    args = parser.parse_args()
    image_paths = (args.old_image, args.image)
    identities = [image_id(image, os.environ) for image in image_paths]
    if len(set(identities)) != 2:
        parser.error("逐台替换需要两份不同的 Worker 镜像")
    hash_text = args.duckdb_library_sha256
    if len(hash_text) != 64 or any(c not in "0123456789abcdef" for c in hash_text):
        parser.error("DuckDB 指纹应为 64 位小写十六进制字符")
    scale = "0.01" if args.source_schema == "tiny" else "1"
    _, template, sql = next(case for case in tpch.source_queries(tpch.TRINO_484, args.trino_source, scale)
                            if case[0] == "q06")
    trino_image = args.trino_image or TRINO_IMAGE
    storage_image = args.seaweedfs_image or SEAWEEDFS_IMAGE
    dependencies = {
        "trino": image_id(trino_image, os.environ), "seaweedfs": image_id(storage_image, os.environ),
    }
    root = args.output_dir.resolve()
    root.mkdir(parents=True, mode=0o700)
    config = root / "s3.json"
    project = f"xduckdb-rollout-{secrets.token_hex(4)}"
    native_port, java_port = tpch.choose_ports([HOST, HOST])
    native, java = (f"http://{HOST}:{port}" for port in (native_port, java_port))
    writer, reader, token = (secrets.token_urlsafe(32) for _ in range(3))
    env = dict(os.environ, XDUCKDB_TRINO_SHARED_SECRET=token,
               XDUCKDB_FIXTURE_READ_SECRET=reader, XDUCKDB_FIXTURE_WRITE_SECRET=writer,
               XDUCKDB_FIXTURE_S3_CONFIG=str(config), XDUCKDB_NATIVE_PORT=str(native_port),
               XDUCKDB_JAVA_PORT=str(java_port), XDUCKDB_SHUTDOWN_TIMEOUT_SECONDS=str(DRAIN_SECONDS),
               XDUCKDB_SHUTDOWN_GRACE_SECONDS=str(GRACE_SECONDS), XDUCKDB_STOP_GRACE_PERIOD=f"{STOP_SECONDS}s",
               ROLLOUT_IMAGE_A=image_paths[0], ROLLOUT_IMAGE_B=image_paths[0],
               ROLLOUT_S3_A=STORAGE + ":8333", ROLLOUT_S3_B=STORAGE + ":8333")
    # Docker bridge 上的 Task 地址和本地 Coordinator 均应直连。
    bypass = ",".join(filter(None, (os.environ.get("no_proxy") or os.environ.get("NO_PROXY"), HOST,
                                    *WORKER_HOSTS.values())))
    os.environ.update(XDUCKDB_TRINO_SHARED_SECRET=token, no_proxy=bypass)
    base = Path(__file__).with_name("compose.yaml").resolve()
    overlay = root / "rollout-compose.json"
    services = {node: {"image": "${ROLLOUT_IMAGE_" + node[-1].upper() + "}",
                       "environment": {"XDUCKDB_S3_ENDPOINT": "${ROLLOUT_S3_" + node[-1].upper() + "}"}}
                for node in NODES}
    # 测试卷跟随本次项目销毁，SeaweedFS 保留默认磁盘保护水位。
    services["storage"] = {"image": storage_image, "volumes": [
        {"type": "tmpfs", "target": "/data", "tmpfs": {"size": 2 * 1024**3, "mode": 0o777}},
    ]}
    services["coordinator"] = {"image": trino_image}
    services["java-reference"] = {"image": trino_image}
    tpch.write_json(overlay, {"services": services})
    compose = [*args.compose, "-p", project, "-f", str(base), "-f", str(overlay)]
    tpch.write_json(root / "identity.json", {
        "project": project, "trino_commit": tpch.TRINO_484, "source_schema": args.source_schema,
        "template_sha256": template, "sql": sql, "compose_sha256": tpch.sha256(base),
        "overlay_sha256": tpch.sha256(overlay), "worker_images": dict(zip(("initial", "replacement"), identities)),
        "dependencies": dependencies, "duckdb_library_sha256": hash_text, "runner_sha256": tpch.sha256(Path(__file__)),
        "common_rollout_sha256": tpch.sha256(Path(exercise_rollout.__code__.co_filename)),
        "drain_seconds": DRAIN_SECONDS, "grace_seconds": GRACE_SECONDS, "stop_seconds": STOP_SECONDS,
    })
    tpch.write_json(config, {"identities": [
        {"name": "writer", "credentials": [{"accessKey": "fixture-writer", "secretKey": writer}], "actions": ["Admin"]},
        {"name": "reader", "credentials": [{"accessKey": "fixture-reader", "secretKey": reader}],
         "actions": ["Read:xduckdb-tables", "List:xduckdb-tables"]},
    ]})
    config.chmod(0o444)
    result = None
    try:
        result = run_rollout(compose, env, root, java, native, image_paths, identities, args, sql)
    finally:
        try:
            subprocess.run([*compose, "down", "--volumes"], env=env, check=True, timeout=120)
        except (OSError, subprocess.SubprocessError) as error:
            print(f"{project}: Compose 清理失败 ({type(error).__name__})", file=sys.stderr)
            if result is not None:
                raise
        finally:
            config.unlink()
    tpch.write_json(root / "result.json", {"status": "PASS", **result})


if __name__ == "__main__":
    main()
