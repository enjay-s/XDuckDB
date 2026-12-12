#!/usr/bin/env python3
"""Validate the repository-local direct dependency manifest.

This checker intentionally covers only the source-controlled supply-chain entry
points. It does not generate a complete SBOM, scan vulnerabilities, verify
signatures, or provide a legal review.
"""

from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
MANIFEST_PATH = REPO_ROOT / "docs" / "dependency-manifest.json"
SPDX_PATH = REPO_ROOT / "docs" / "direct-dependencies.spdx.json"
NOTICE_PATH = REPO_ROOT / "THIRD_PARTY_NOTICES.md"
SUPPLY_CHAIN_PATH = REPO_ROOT / "docs" / "supply-chain.md"
README_PATH = REPO_ROOT / "README.md"
DOCS_README_PATH = REPO_ROOT / "docs" / "README.md"
SECURITY_PATH = REPO_ROOT / "SECURITY.md"

EXPECTED_COMPONENTS = {
    "XDuckDB",
    "DuckDB",
    "DuckDB httpfs extension",
    "Trino",
    "Ubuntu",
    "OpenSSL",
    "GNU libstdc++",
    "Eclipse Temurin JDK",
    "SQLite JDBC",
    "SeaweedFS",
}

EXPECTED_SPDX_PACKAGES = {
    "XDuckDB",
    "DuckDB",
    "DuckDB httpfs extension",
    "Trino",
    "Ubuntu",
    "OpenSSL",
    "GNU libstdc++",
    "Eclipse Temurin JDK",
    "SQLite JDBC",
    "SeaweedFS",
}

EXPECTED_SHA256 = {
    "DuckDB httpfs extension": "ee6c7d7e60a5da1b6f6bf6156b4298b55ddce0496a5bfe628bd6ab6d47eb8e3e",
    "Trino": "4b2d05f2e52fcc156b2f137cabc886353e5dde782d12bf71e290ffc13463b81a",
    "Ubuntu": "261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2",
    "Eclipse Temurin JDK": "987387933b64b9833846dee373b640440d3e1fd48a04804ec01a6dbf718e8ab8",
    "SQLite JDBC": "29eda0d1e5ab235b0f1baad05c531106c59c4a72c92a51a4b9c1a4e4c84abffe",
    "SeaweedFS": "e20d33496bb982551add00186127794731c61933f49d50e3c37ffbc80853cee9",
}


def fail(message: str) -> None:
    """记录审计失败并以指定退出码结束命令行检查。"""
    print(f"supply-chain manifest check failed: {message}", file=sys.stderr)
    raise SystemExit(1)


def load_manifest() -> dict:
    """读取并解析供应链依赖清单，校验 JSON 结构和必要字段。"""
    try:
        return json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        fail(f"{MANIFEST_PATH} is not valid JSON: {exc}")


def load_spdx() -> dict:
    """读取并解析 SPDX JSON 文档，供组件和包级合同核对。"""
    try:
        return json.loads(SPDX_PATH.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        fail(f"{SPDX_PATH} is not valid JSON: {exc}")


def find_component(manifest: dict, name: str) -> dict:
    """在依赖清单中按组件名定位唯一记录。"""
    for component in manifest.get("components", []):
        if component.get("name") == name:
            return component
    fail(f"missing component {name!r}")


def require_text(path: Path, needles: list[str]) -> str:
    """确认文件包含指定文本，缺失时加入审计失败。"""
    if not path.exists():
        fail(f"missing required file {path.relative_to(REPO_ROOT)}")
    text = path.read_text(encoding="utf-8")
    for needle in needles:
        if needle not in text:
            fail(f"{path.relative_to(REPO_ROOT)} missing text {needle!r}")
    return text


def sha256_text(path: Path) -> str:
    """计算文本 UTF-8 字节的 SHA256，用于稳定比较合同内容。"""
    return hashlib.sha256(path.read_bytes()).hexdigest()


def serialized_contains(value: object, needle: str) -> bool:
    """检查序列化后的 JSON 文本是否包含必需合同字段。"""
    return needle in json.dumps(value, sort_keys=True)


def main() -> int:
    """校验依赖清单和 SPDX 种子的 JSON 结构、条目一致性及供应链合同，失败时返回非零退出码。"""
    manifest = load_manifest()
    if manifest.get("schema") != "xduckdb.dependency-manifest/v1":
        fail("unexpected manifest schema")
    if manifest.get("status") != "partial_direct_dependency_manifest":
        fail("manifest must remain explicitly partial until a full SBOM replaces it")

    components = {component.get("name") for component in manifest.get("components", [])}
    missing = EXPECTED_COMPONENTS - components
    if missing:
        fail(f"missing expected components: {sorted(missing)}")

    baseline = manifest.get("review_baseline", {})
    if baseline.get("trino_commit") != "e2d50bb733e193607c44be84ad80ce2430ba1d01":
        fail("Trino 484 baseline commit drifted")
    if baseline.get("duckdb_commit") != "d54cbbe3df17e8e5ce68312f483b4155836112aa":
        fail("DuckDB v2.0.0 baseline commit drifted")

    xduckdb = find_component(manifest, "XDuckDB")
    if xduckdb.get("license") != "Apache-2.0":
        fail("XDuckDB license must be Apache-2.0")
    duckdb = find_component(manifest, "DuckDB")
    if duckdb.get("license") != "MIT":
        fail("DuckDB license must be MIT")
    if duckdb.get("integrity", {}).get("git_commit") != baseline["duckdb_commit"]:
        fail("DuckDB component commit does not match review baseline")

    trino = find_component(manifest, "Trino")
    if trino.get("license") != "Apache-2.0":
        fail("Trino license must be Apache-2.0")
    if trino.get("integrity", {}).get("git_commit") != baseline["trino_commit"]:
        fail("Trino component commit does not match review baseline")

    for name, digest in EXPECTED_SHA256.items():
        component = find_component(manifest, name)
        serialized = json.dumps(component, sort_keys=True)
        if digest not in serialized:
            fail(f"{name} missing expected sha256/digest {digest}")

    for component in manifest["components"]:
        for evidence in component.get("evidence", []):
            if not (REPO_ROOT / evidence).exists():
                fail(f"{component['name']} evidence path does not exist: {evidence}")

    spdx = load_spdx()
    if spdx.get("spdxVersion") != "SPDX-2.3":
        fail("SPDX seed document must use SPDX-2.3")
    if spdx.get("dataLicense") != "CC0-1.0":
        fail("SPDX seed document must use CC0-1.0 data license")
    if "not a complete SBOM" not in spdx.get("documentComment", ""):
        fail("SPDX seed document must explicitly state that it is not a complete SBOM")
    if baseline["xduckdb_commit"] not in spdx.get("documentNamespace", ""):
        fail("SPDX document namespace does not include the XDuckDB baseline commit")

    spdx_packages = {package.get("name") for package in spdx.get("packages", [])}
    missing_spdx = EXPECTED_SPDX_PACKAGES - spdx_packages
    if missing_spdx:
        fail(f"SPDX seed missing expected packages: {sorted(missing_spdx)}")

    if len(spdx.get("relationships", [])) < len(EXPECTED_SPDX_PACKAGES):
        fail("SPDX seed must DESCRIBE every expected direct dependency package")

    for name, digest in EXPECTED_SHA256.items():
        package = next((pkg for pkg in spdx.get("packages", []) if pkg.get("name") == name), None)
        if not package:
            fail(f"SPDX seed missing package {name!r}")
        if not serialized_contains(package, digest):
            fail(f"SPDX seed package {name} missing expected sha256/digest {digest}")

    for name, license_id in {"XDuckDB": "Apache-2.0", "DuckDB": "MIT", "Trino": "Apache-2.0"}.items():
        package = next((pkg for pkg in spdx.get("packages", []) if pkg.get("name") == name), None)
        if not package:
            fail(f"SPDX seed missing package {name!r}")
        if package.get("licenseDeclared") != license_id:
            fail(f"SPDX seed package {name} must declare {license_id}")

    gaps = "\n".join(manifest.get("known_gaps", []))
    for required_gap in ["not a CycloneDX or SPDX complete SBOM", "vulnerability scanning", "legal review"]:
        if required_gap not in gaps:
            fail(f"known_gaps missing {required_gap!r}")

    require_text(
        NOTICE_PATH,
        [
            "DuckDB",
            "Trino server 484",
            "未闭合边界",
            "不是完整法律意见",
        ],
    )
    require_text(
        SUPPLY_CHAIN_PATH,
        [
            "direct-dependencies.spdx.json",
            "传递许可证归集",
            "容器漏洞扫描",
            "供应链签名",
            "法律审查",
        ],
    )
    require_text(README_PATH, ["docs/supply-chain.md", "THIRD_PARTY_NOTICES.md"])
    require_text(DOCS_README_PATH, ["supply-chain.md"])
    require_text(SECURITY_PATH, ["THIRD_PARTY_NOTICES.md", "docs/supply-chain.md", "SBOM"])

    print(
        "supply-chain manifest check PASS:",
        f"components={len(components)}",
        f"manifest_sha256={sha256_text(MANIFEST_PATH)}",
        f"spdx_sha256={sha256_text(SPDX_PATH)}",
        f"notice_sha256={sha256_text(NOTICE_PATH)}",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
