#!/usr/bin/env python3
"""为最终镜像中的三份直接运行文件补写确定性 SPDX package owner。

Syft 能可靠识别文件摘要和层来源，但不会把手工 COPY 的二进制自动归到
XDuckDB、DuckDB 或 httpfs 扩展的直接依赖包。该工具只消费已由
``runtime_build_materials.py bind`` 校验的构建材料、镜像身份和指纹，
在复制的 SPDX 文档上增加三个非容器 package 与唯一 ``CONTAINS`` 关系。

工具不联网、不执行构建、不重新解释二进制，也不把绑定结果声明为法律
批准或完整供应链证明。
"""

from __future__ import annotations

import argparse
import copy
import hashlib
import json
import re
import sys
from pathlib import Path

if __package__:
    from . import final_image_license_gate as gate
    from . import final_image_runtime_sbom_gate as runtime_gate
else:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import final_image_license_gate as gate
    import final_image_runtime_sbom_gate as runtime_gate


MAX_SPDX_BYTES = 32 * 1024 * 1024
MAX_MATERIAL_BYTES = 8 * 1024 * 1024
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
COMMIT = re.compile(r"[0-9a-f]{40}\Z")
SPDX_ID = re.compile(r"SPDXRef-[A-Za-z0-9.-]+\Z")


class OwnerBindingError(ValueError):
    """只携带固定错误类别，避免把输入正文或路径写入 CI 日志。"""


def require(condition: bool, category: str) -> None:
    """条件不成立时失败关闭，不通过默认值补齐缺失身份。"""
    if not condition:
        raise OwnerBindingError(category)


def read_json(path: Path, limit: int) -> dict:
    """使用许可证门禁的有界严格 JSON 读取器。"""
    raw = gate.read_report(path)
    require(len(raw) <= limit, "input_budget_exceeded")
    value = json.loads(
        raw,
        object_pairs_hook=gate.unique_object,
        parse_constant=gate.reject_constant,
    )
    require(isinstance(value, dict), "invalid_json_object")
    return value


def normalized_path(value: object) -> str:
    """统一 SPDX 中绝对路径和 ``./`` 前缀。"""
    require(isinstance(value, str), "invalid_file_path")
    if value.startswith("./"):
        value = value[2:]
    if value.startswith("/"):
        value = value[1:]
    require(value and "\\" not in value and not value.startswith("../"), "unsafe_file_path")
    return value


def sha256_bytes(raw: bytes) -> str:
    """计算绑定报告使用的稳定摘要。"""
    return hashlib.sha256(raw).hexdigest()


def canonical_bytes(document: dict) -> bytes:
    """生成与产品验收器一致的确定性 SPDX 字节。"""
    return (json.dumps(document, sort_keys=True, ensure_ascii=False, indent=2) + "\n").encode()


def fingerprint_map(raw: bytes) -> dict[str, str]:
    """复用运行文件门禁，解析含容器诊断前缀的 sha256sum 输出。"""
    return runtime_gate.parse_fingerprints(raw)


def owner_specs(material: dict, identity: dict, fingerprints: dict[str, str]) -> list[dict]:
    """从构建材料构造三个 owner 合同，并核对版本、摘要和镜像身份。"""
    require(material.get("schema") == "xduckdb.build-materials/v1", "invalid_material_schema")
    commit = material.get("worker_commit")
    require(isinstance(commit, str) and COMMIT.fullmatch(commit), "invalid_worker_commit")
    require(identity.get("worker_source_commit") == commit, "identity_commit_mismatch")
    require(identity.get("worker_source_dirty") is False, "dirty_worker_source")
    image_id = identity.get("image_id")
    require(isinstance(image_id, str) and re.fullmatch(r"sha256:[0-9a-f]{64}", image_id),
            "invalid_image_id")

    outputs = material.get("outputs")
    require(isinstance(outputs, list) and len(outputs) == 3, "invalid_material_outputs")
    by_path = {}
    for item in outputs:
        require(isinstance(item, dict), "invalid_output_record")
        path = normalized_path(item.get("path"))
        digest = item.get("sha256")
        require(path not in by_path and isinstance(digest, str) and SHA256.fullmatch(digest),
                "invalid_output_record")
        require(fingerprints.get(path) == digest, "fingerprint_material_mismatch")
        by_path[path] = digest

    duckdb = material.get("duckdb")
    httpfs = material.get("httpfs")
    require(isinstance(duckdb, dict) and isinstance(httpfs, dict), "invalid_component_material")
    duckdb_commit = duckdb.get("commit")
    httpfs_commit = httpfs.get("commit")
    httpfs_output = httpfs.get("output_sha256")
    require(isinstance(duckdb_commit, str) and COMMIT.fullmatch(duckdb_commit),
            "invalid_duckdb_commit")
    require(isinstance(httpfs_commit, str) and COMMIT.fullmatch(httpfs_commit),
            "invalid_httpfs_commit")
    require(isinstance(httpfs_output, str) and SHA256.fullmatch(httpfs_output),
            "invalid_httpfs_digest")

    return [
        {
            "path": "usr/local/bin/xduckdb-local-worker",
            "package": "XDuckDB",
            "spdx_id": "SPDXRef-Package-XDuckDB-Runtime",
            "version": commit,
            "license": "Apache-2.0",
            "download": "https://github.com/enjay-s/XDuckDB",
            "purl": f"pkg:github/enjay-s/XDuckDB@{commit}",
            "digest": by_path["usr/local/bin/xduckdb-local-worker"],
        },
        {
            "path": "usr/local/lib/libduckdb.so",
            "package": "DuckDB",
            "spdx_id": "SPDXRef-Package-DuckDB-Runtime",
            "version": f"v2.0.0@{duckdb_commit}",
            "license": "MIT",
            "download": "https://github.com/duckdb/duckdb.git",
            "purl": f"pkg:github/duckdb/duckdb@{duckdb_commit}",
            "digest": by_path["usr/local/lib/libduckdb.so"],
        },
        {
            "path": "usr/local/lib/httpfs.duckdb_extension",
            "package": "DuckDB httpfs extension",
            "spdx_id": "SPDXRef-Package-DuckDB-Httpfs-Runtime",
            "version": f"v2.0.0@{httpfs_commit}",
            "license": "MIT",
            "download": httpfs.get("url"),
            "purl": (
                f"pkg:generic/duckdb-httpfs@{httpfs_commit}"
                "?arch=linux_amd64"
            ),
            "digest": by_path["usr/local/lib/httpfs.duckdb_extension"],
        },
    ]


def index_runtime_files(spdx: dict, specs: list[dict]) -> dict[str, dict]:
    """按规范路径唯一索引目标文件，并核对 SPDX 摘要与材料摘要一致。"""
    files = gate.array(spdx.get("files", []))
    wanted = {spec["path"]: spec for spec in specs}
    found: dict[str, dict] = {}
    for item in files:
        require(isinstance(item, dict), "invalid_spdx_file")
        path = normalized_path(item.get("fileName"))
        if path not in wanted:
            continue
        require(path not in found, "duplicate_runtime_file")
        file_id = item.get("SPDXID")
        require(isinstance(file_id, str) and SPDX_ID.fullmatch(file_id), "invalid_file_id")
        digests = {
            entry.get("algorithm"): entry.get("checksumValue")
            for entry in item.get("checksums", [])
            if isinstance(entry, dict)
        }
        require(digests.get("SHA256") == wanted[path]["digest"], "spdx_file_digest_mismatch")
        found[path] = item
    require(set(found) == set(wanted), "missing_runtime_file")
    return found


def bind_document(spdx: dict, material: dict, identity: dict, fingerprint_raw: bytes) -> tuple[dict, dict]:
    """返回绑定后的新 SPDX 和固定结构报告，不修改输入对象。"""
    gate.audit_document(spdx)
    fingerprints = fingerprint_map(fingerprint_raw)
    specs = owner_specs(material, identity, fingerprints)
    files = index_runtime_files(spdx, specs)

    document = copy.deepcopy(spdx)
    existing_ids = {
        item.get("SPDXID")
        for item in document.get("packages", []) + document.get("files", [])
        if isinstance(item, dict)
    }
    relationships = document.setdefault("relationships", [])
    require(isinstance(relationships, list), "invalid_relationships")
    package_ids = {
        item.get("SPDXID")
        for item in document.get("packages", [])
        if isinstance(item, dict)
    }
    existing_owners: dict[str, set[str]] = {}
    for relation in relationships:
        if not isinstance(relation, dict):
            continue
        if relation.get("relationshipType") == "CONTAINS":
            owner, file_id = relation.get("spdxElementId"), relation.get("relatedSpdxElement")
            if owner in package_ids and isinstance(file_id, str):
                existing_owners.setdefault(file_id, set()).add(owner)
    for spec in specs:
        file_id = files[spec["path"]]["SPDXID"]
        require(not existing_owners.get(file_id), "runtime_file_already_owned")
    existing_edges = {
        (relation.get("spdxElementId"), relation.get("relationshipType"),
         relation.get("relatedSpdxElement"))
        for relation in relationships
        if isinstance(relation, dict)
    }
    root_ids = {
        relation.get("relatedSpdxElement")
        for relation in relationships
        if relation.get("spdxElementId") == "SPDXRef-DOCUMENT"
        and relation.get("relationshipType") == "DESCRIBES"
    }
    require(len(root_ids) == 1, "invalid_image_root")
    root_id = next(iter(root_ids))

    added_packages = []
    added_relationships = []
    bindings = []
    for spec in specs:
        package_id = spec["spdx_id"]
        file_id = files[spec["path"]]["SPDXID"]
        require(package_id not in existing_ids, "owner_package_id_conflict")
        package = {
            "name": spec["package"],
            "SPDXID": package_id,
            "versionInfo": spec["version"],
            "downloadLocation": spec["download"],
            "filesAnalyzed": False,
            "licenseConcluded": spec["license"],
            "licenseDeclared": spec["license"],
            "copyrightText": "NOASSERTION",
            "primaryPackagePurpose": "LIBRARY" if spec["package"] != "XDuckDB" else "APPLICATION",
            "checksums": [{
                "algorithm": "SHA256",
                "checksumValue": spec["digest"],
            }],
            "externalRefs": [{
                "referenceCategory": "PACKAGE-MANAGER",
                "referenceType": "purl",
                "referenceLocator": spec["purl"],
            }],
            "comment": "Deterministic runtime owner binding from verified build materials.",
        }
        document["packages"].append(package)
        added_packages.append(package_id)
        existing_ids.add(package_id)

        package_edge = {
            "spdxElementId": root_id,
            "relationshipType": "CONTAINS",
            "relatedSpdxElement": package_id,
        }
        contains = {
            "spdxElementId": package_id,
            "relationshipType": "CONTAINS",
            "relatedSpdxElement": file_id,
        }
        for relation in (package_edge, contains):
            key = (relation["spdxElementId"], relation["relationshipType"],
                   relation["relatedSpdxElement"])
            require(key not in existing_edges, "duplicate_owner_relationship")
            relationships.append(relation)
            existing_edges.add(key)
            added_relationships.append(relation)

        file_item = next(item for item in document["files"]
                         if item.get("SPDXID") == file_id)
        file_item["licenseConcluded"] = spec["license"]
        file_item["licenseInfoInFiles"] = [spec["license"]]
        bindings.append({
            "path": spec["path"],
            "package": spec["package"],
            "package_spdx_id": package_id,
            "file_spdx_id": file_id,
            "sha256": spec["digest"],
        })

    document["comment"] = (
        "Runtime package ownership was deterministically bound from verified "
        "build materials. This does not authenticate provenance or legal clearance."
    )
    gate.audit_document(document)
    report = {
        "schema": "xduckdb.runtime-package-owner-binding/v1",
        "status": "BOUND_RUNTIME_PACKAGE_OWNERS",
        "image_id": identity["image_id"],
        "worker_commit": identity["worker_source_commit"],
        "packages_added": len(added_packages),
        "relationships_added": len(added_relationships),
        "runtime_files_bound": len(bindings),
        "bindings": bindings,
        "legal_acceptance": "NOT_ASSESSED",
        "build_provenance": "NOT_AUTHENTICATED",
        "transitive_coverage": "NOT_ASSESSED",
    }
    return document, report


def main(argv: list[str] | None = None) -> int:
    """读取同身份材料并输出 owner-bound SPDX 与绑定报告。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--spdx", type=Path, required=True)
    parser.add_argument("--materials", type=Path, required=True)
    parser.add_argument("--identity", type=Path, required=True)
    parser.add_argument("--fingerprints", type=Path, required=True)
    parser.add_argument("--output-spdx", type=Path, required=True)
    parser.add_argument("--output-report", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        spdx_raw = gate.read_report(args.spdx)
        require(len(spdx_raw) <= MAX_SPDX_BYTES, "input_budget_exceeded")
        spdx = json.loads(spdx_raw, object_pairs_hook=gate.unique_object,
                          parse_constant=gate.reject_constant)
        require(isinstance(spdx, dict), "invalid_spdx_document")
        material = read_json(args.materials, MAX_MATERIAL_BYTES)
        identity = read_json(args.identity, MAX_MATERIAL_BYTES)
        fingerprint_raw = gate.read_report(args.fingerprints)
        require(len(fingerprint_raw) <= 64 * 1024, "fingerprint_budget_exceeded")
        document, report = bind_document(spdx, material, identity, fingerprint_raw)
        spdx_output = canonical_bytes(document)
        material_raw = gate.read_report(args.materials)
        identity_raw = gate.read_report(args.identity)
        report["input_sha256"] = {
            "spdx": sha256_bytes(spdx_raw),
            "materials": sha256_bytes(material_raw),
            "identity": sha256_bytes(identity_raw),
            "fingerprints": sha256_bytes(fingerprint_raw),
        }
        report["output_sha256"] = {"spdx": sha256_bytes(spdx_output)}
        report_output = canonical_bytes(report)
        require(not args.output_spdx.exists() and not args.output_report.exists(),
                "output_exists")
        args.output_spdx.write_bytes(spdx_output)
        args.output_report.write_bytes(report_output)
        print(json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2))
        return 0
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(json.dumps({"status": "ERROR", "error_category": str(error) or "invalid_input"},
                         sort_keys=True), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
