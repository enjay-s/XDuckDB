#!/usr/bin/env python3
"""运行文件 owner 绑定器的正反合同测试。"""

from __future__ import annotations

import copy
import json
import sys
import tempfile
import unittest
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import runtime_package_owner_bind as binder


PATHS = [
    "usr/local/bin/xduckdb-local-worker",
    "usr/local/lib/libduckdb.so",
    "usr/local/lib/httpfs.duckdb_extension",
]
DIGESTS = {
    PATHS[0]: "a" * 64,
    PATHS[1]: "b" * 64,
    PATHS[2]: "c" * 64,
}
COMMIT = "1" * 40
DUCKDB_COMMIT = "2" * 40


def spdx_document() -> dict:
    """构造满足许可证门禁的最小容器 SPDX 和三个目标文件。"""
    files = []
    for index, path in enumerate(PATHS):
        files.append({
            "fileName": path,
            "SPDXID": f"SPDXRef-File-{index}",
            "checksums": [{"algorithm": "SHA256", "checksumValue": DIGESTS[path]}],
            "licenseConcluded": "NOASSERTION",
            "licenseInfoInFiles": ["NOASSERTION"],
        })
    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "fixture",
        "documentNamespace": "https://example.invalid/fixture",
        "creationInfo": {"created": "2026-12-15T00:00:00Z", "creators": ["Tool: test"]},
        "packages": [{
            "name": "fixture-image",
            "SPDXID": "SPDXRef-Image",
            "versionInfo": COMMIT,
            "downloadLocation": "NOASSERTION",
            "licenseConcluded": "NOASSERTION",
            "licenseDeclared": "NOASSERTION",
            "primaryPackagePurpose": "CONTAINER",
        }, {
            "name": "existing-debug-package",
            "SPDXID": "SPDXRef-Existing-Package",
            "versionInfo": "1.0",
            "downloadLocation": "NOASSERTION",
            "licenseConcluded": "MIT",
            "licenseDeclared": "MIT",
        }],
        "files": files,
        "relationships": [{
            "spdxElementId": "SPDXRef-DOCUMENT",
            "relationshipType": "DESCRIBES",
            "relatedSpdxElement": "SPDXRef-Image",
        }],
    }


def material() -> dict:
    """构造与摘要和提交身份一致的构建材料。"""
    return {
        "schema": "xduckdb.build-materials/v1",
        "worker_commit": COMMIT,
        "duckdb": {"commit": DUCKDB_COMMIT},
        "httpfs": {
            "commit": "3" * 40,
            "url": "https://extensions.duckdb.org/v2.0.0/linux_amd64/httpfs.duckdb_extension.gz",
            "output_sha256": DIGESTS[PATHS[2]],
        },
        "outputs": [
            {"path": path, "sha256": DIGESTS[path]}
            for path in PATHS
        ],
    }


def identity() -> dict:
    """构造与材料提交和镜像摘要一致的最小身份合同。"""
    return {
        "worker_source_commit": COMMIT,
        "worker_source_dirty": False,
        "image_id": "sha256:" + "d" * 64,
    }


def fingerprints() -> bytes:
    """构造标准 sha256sum 指纹输入。"""
    return "".join(f"{DIGESTS[path]}  /{path}\n" for path in PATHS).encode()


class OwnerBindingTest(unittest.TestCase):
    """验证绑定结果、失败关闭和 CLI 输出。"""

    def test_bind_adds_unique_owners_and_edges(self) -> None:
        """正例必须为三个文件各增加一个非容器 owner 和一条 CONTAINS 边。"""
        document, report = binder.bind_document(
            spdx_document(), material(), identity(), fingerprints()
        )
        self.assertEqual(report["runtime_files_bound"], 3)
        self.assertEqual(report["packages_added"], 3)
        self.assertEqual(report["relationships_added"], 6)
        self.assertEqual(len(document["packages"]), 5)

        owners: dict[str, set[str]] = {}
        for relation in document["relationships"]:
            if relation["relationshipType"] != "CONTAINS":
                continue
            owners.setdefault(relation["relatedSpdxElement"], set()).add(
                relation["spdxElementId"]
            )
        for index in range(3):
            self.assertEqual(len(owners[f"SPDXRef-File-{index}"]), 1)

        names = {
            package["name"]
            for package in document["packages"]
            if package["SPDXID"] in {
                "SPDXRef-Package-XDuckDB-Runtime",
                "SPDXRef-Package-DuckDB-Runtime",
                "SPDXRef-Package-DuckDB-Httpfs-Runtime",
            }
        }
        self.assertEqual(names, {
            "XDuckDB", "DuckDB", "DuckDB httpfs extension"
        })
        root_to_packages = {
            relation["relatedSpdxElement"]
            for relation in document["relationships"]
            if relation["spdxElementId"] == "SPDXRef-Image"
            and relation["relationshipType"] == "CONTAINS"
        }
        self.assertEqual(root_to_packages, {
            "SPDXRef-Package-XDuckDB-Runtime",
            "SPDXRef-Package-DuckDB-Runtime",
            "SPDXRef-Package-DuckDB-Httpfs-Runtime",
        })

    def test_input_document_is_not_mutated(self) -> None:
        """绑定器必须返回副本，便于调用方保留原始 Syft SPDX。"""
        source = spdx_document()
        before = copy.deepcopy(source)
        binder.bind_document(source, material(), identity(), fingerprints())
        self.assertEqual(source, before)

    def test_digest_mismatch_rejected(self) -> None:
        """SPDX 摘要、材料或指纹任一不一致都不能创建 owner。"""
        bad_material = material()
        bad_material["outputs"][0]["sha256"] = "f" * 64
        with self.assertRaisesRegex(binder.OwnerBindingError, "fingerprint_material_mismatch"):
            binder.bind_document(spdx_document(), bad_material, identity(), fingerprints())

        bad_spdx = spdx_document()
        bad_spdx["files"][0]["checksums"][0]["checksumValue"] = "f" * 64
        with self.assertRaisesRegex(binder.OwnerBindingError, "spdx_file_digest_mismatch"):
            binder.bind_document(bad_spdx, material(), identity(), fingerprints())

    def test_commit_and_dirty_identity_rejected(self) -> None:
        """旧提交或 dirty 材料不能绑定到当前镜像身份。"""
        bad_identity = identity()
        bad_identity["worker_source_commit"] = "e" * 40
        with self.assertRaisesRegex(binder.OwnerBindingError, "identity_commit_mismatch"):
            binder.bind_document(spdx_document(), material(), bad_identity, fingerprints())

        dirty_identity = identity()
        dirty_identity["worker_source_dirty"] = True
        with self.assertRaisesRegex(binder.OwnerBindingError, "dirty_worker_source"):
            binder.bind_document(spdx_document(), material(), dirty_identity, fingerprints())

    def test_existing_owner_edges_rejected(self) -> None:
        """已经存在 owner 关系时拒绝重复绑定，避免歧义。"""
        document = spdx_document()
        document["relationships"].append({
            "spdxElementId": "SPDXRef-Existing-Package",
            "relationshipType": "CONTAINS",
            "relatedSpdxElement": "SPDXRef-File-0",
        })
        with self.assertRaisesRegex(binder.OwnerBindingError, "runtime_file_already_owned"):
            binder.bind_document(document, material(), identity(), fingerprints())

    def test_cli_writes_deterministic_outputs(self) -> None:
        """CLI 必须生成可重复的 SPDX 和报告，且拒绝覆盖已有输出。"""
        local_run = TESTS_DIR.parent / "test/localrun"
        local_run.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=local_run) as temporary:
            root = Path(temporary)
            spdx_path = root / "spdx.json"
            material_path = root / "materials.json"
            identity_path = root / "identity.json"
            fingerprints_path = root / "fingerprints.txt"
            output_spdx = root / "bound.spdx.json"
            output_report = root / "report.json"
            spdx_path.write_text(json.dumps(spdx_document()), encoding="utf-8")
            material_path.write_text(json.dumps(material()), encoding="utf-8")
            identity_path.write_text(json.dumps(identity()), encoding="utf-8")
            fingerprints_path.write_bytes(fingerprints())
            argv = [
                "--spdx", str(spdx_path), "--materials", str(material_path),
                "--identity", str(identity_path), "--fingerprints", str(fingerprints_path),
                "--output-spdx", str(output_spdx), "--output-report", str(output_report),
            ]
            self.assertEqual(binder.main(argv), 0)
            first_spdx = output_spdx.read_bytes()
            first_report = output_report.read_bytes()
            self.assertEqual(binder.main(argv), 2)
            self.assertEqual(output_spdx.read_bytes(), first_spdx)
            self.assertEqual(output_report.read_bytes(), first_report)

            second_spdx = root / "bound-2.spdx.json"
            second_report = root / "report-2.json"
            argv[argv.index(str(output_spdx))] = str(second_spdx)
            argv[argv.index(str(output_report))] = str(second_report)
            self.assertEqual(binder.main(argv), 0)
            self.assertEqual(second_spdx.read_bytes(), first_spdx)


if __name__ == "__main__":
    unittest.main()
