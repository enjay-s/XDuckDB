#!/usr/bin/env python3
"""审计 Worker 环境变量与配置文档之间的合同一致性。

该 Gate 从 ``src/server/main.cpp`` 提取进程直接读取的 ``XDUCKDB_*`` 变量，
确认它们全部出现在 ``docs/configuration.md``，并校验 Compose、Java Reference
和诊断 Runner 使用的编排/夹具变量已在配置文档中分类。它只检查配置合同，
不替代启动测试、真实部署或环境变量取值边界验证。
"""

from __future__ import annotations

import re
import sys
from dataclasses import dataclass
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
MAIN_PATH = REPO_ROOT / "src" / "server" / "main.cpp"
COMPOSE_PATH = REPO_ROOT / "deploy" / "native-iceberg" / "compose.yaml"
RUN_DEMO_PATH = REPO_ROOT / "deploy" / "native-iceberg" / "run_demo.py"
JAVA_RUNNER_PATHS = tuple(
    sorted((REPO_ROOT / "deploy" / "java-reference").glob("*.py"))
)

ENV_VARIABLE_PATTERN = re.compile(r"XDUCKDB_[A-Z0-9_]+")
# 该名称是日志脱敏握手的协议标记，不是进程读取的环境变量。
NON_CONFIG_VARIABLES = frozenset({"XDUCKDB_REDACTION_HANDSHAKE_V1"})


@dataclass(frozen=True)
class ConfigurationContract:
    """保存一组必须在配置文档中登记的环境变量及其归属。"""

    owner: str
    variables: frozenset[str]
    section_markers: tuple[str, ...]


def extract_environment_variables(source: str) -> set[str]:
    """提取源码或配置文本中的全部 ``XDUCKDB_*`` 变量名。"""
    return set(ENV_VARIABLE_PATTERN.findall(source))


def worker_process_variables(main_source: str) -> set[str]:
    """提取 Worker 进程入口直接读取的配置变量。

    ``main.cpp`` 是正式进程配置 owner。Dockerfile 中的
    ``XDUCKDB_HTTPFS_EXTENSION`` 是同一变量的镜像默认值，不单独形成第二份合同。
    """
    return extract_environment_variables(main_source)


def compose_orchestration_variables(compose_source: str) -> set[str]:
    """提取 Compose 文件声明的变量，包含插值变量和容器内显式变量。"""
    return extract_environment_variables(compose_source)


def runner_variables(runner_sources: list[str]) -> set[str]:
    """提取演示和 Java Reference Runner 引用的变量。"""
    variables: set[str] = set()
    for source in runner_sources:
        variables.update(extract_environment_variables(source))
    return variables


def build_contracts(repo_root: Path = REPO_ROOT) -> tuple[ConfigurationContract, ...]:
    """构造进程、Compose 和 Runner 三层配置文档合同。"""
    main_path = repo_root / "src" / "server" / "main.cpp"
    compose_path = repo_root / "deploy" / "native-iceberg" / "compose.yaml"
    run_demo_path = repo_root / "deploy" / "native-iceberg" / "run_demo.py"
    java_runner_paths = tuple(
        sorted((repo_root / "deploy" / "java-reference").glob("*.py"))
    )
    main_source = main_path.read_text(encoding="utf-8")
    compose_source = compose_path.read_text(encoding="utf-8")
    runner_sources = [run_demo_path.read_text(encoding="utf-8")]
    runner_sources.extend(path.read_text(encoding="utf-8") for path in java_runner_paths)

    process_variables = worker_process_variables(main_source)
    compose_only_variables = (
        compose_orchestration_variables(compose_source) - process_variables
    ) - NON_CONFIG_VARIABLES
    runner_only_variables = (
        runner_variables(runner_sources)
        - process_variables
        - compose_only_variables
    ) - NON_CONFIG_VARIABLES

    return (
        ConfigurationContract(
            owner="worker-process",
            variables=frozenset(process_variables),
            section_markers=(
                "## 节点、认证和传输",
                "## DuckDB、内存和溢写",
                "## Exchange、Task 和 HTTP",
                "## 停机",
                "## 执行开关",
                "## S3/REST Catalog",
            ),
        ),
        ConfigurationContract(
            owner="compose-orchestration",
            variables=frozenset(compose_only_variables),
            section_markers=("## Compose 编排变量",),
        ),
        ConfigurationContract(
            owner="test-and-diagnostic-runner",
            variables=frozenset(runner_only_variables),
            section_markers=(
                "## Compose 编排变量",
                "## 测试、夹具和诊断变量",
            ),
        ),
    )


def audit_configuration_contract(repo_root: Path = REPO_ROOT) -> list[str]:
    """核对配置变量均在 canonical 配置文档的对应章节登记。"""
    config_path = repo_root / "docs" / "configuration.md"
    config_text = config_path.read_text(encoding="utf-8")
    failures: list[str] = []

    for contract in build_contracts(repo_root):
        sections: list[str] = []
        for marker in contract.section_markers:
            section_start = config_text.find(marker)
            if section_start == -1:
                failures.append(f"missing configuration section: {marker}")
                continue
            next_section = config_text.find(
                "\n## ", section_start + len(marker)
            )
            sections.append(
                config_text[section_start:next_section]
                if next_section != -1
                else config_text[section_start:]
            )
        documented = extract_environment_variables("\n".join(sections))
        missing = sorted(contract.variables - documented)
        for variable in missing:
            failures.append(
                f"{contract.owner} variable {variable} is missing from "
                f"{config_path.relative_to(repo_root)} sections {', '.join(contract.section_markers)}"
            )

    return failures


def main() -> int:
    """执行配置合同审计并输出有界结果。"""
    failures = audit_configuration_contract()
    if failures:
        print("configuration contract audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    contracts = build_contracts(REPO_ROOT)
    counts = ", ".join(f"{item.owner}={len(item.variables)}" for item in contracts)
    print(f"configuration contract audit PASS: {counts}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
