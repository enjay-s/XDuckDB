#!/usr/bin/env python3
"""运行材料生产者的合同与失败用例；合成输入不代表真实构建来源。"""

from __future__ import annotations

import copy
import io
import json
import os
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tests import runtime_build_materials as producer


class MaterialProducerTest(unittest.TestCase):
    """只在产品受控 localrun 目录创建临时夹具，不访问外部服务。"""

    def setUp(self):
        """每例使用独立临时目录并注册回收。"""
        local = Path(__file__).resolve().parents[1] / "test/localrun"
        local.mkdir(parents=True, exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(prefix="material-contract-", dir=local)
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def write(self, name, raw):
        """创建合成输入，路径固定在当前测试目录。"""
        file = self.root / name
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(raw)
        return file

    def snapshot(self):
        """合成最小源码集合，用真实文件摘要构成快照。"""
        names = producer.COPY_FILES | {
            producer.PATCH_INPUT, producer.PATCH, "src/main.cpp", producer.DUCKDB + "/LICENSE"}
        files = []
        for name in sorted(names):
            if name == "Dockerfile":
                raw = (
                    "FROM ubuntu AS build\n"
                    "ARG BUILD_JOBS=2\n"
                    "RUN echo \"$BUILD_JOBS\"\n"
                    "FROM build AS build-materials\n"
                    "ARG BUILD_JOBS=2\n"
                    "COPY build-context/source-snapshot.json /build-context/source-snapshot.json\n"
                    "RUN python3 measure --snapshot /build-context/source-snapshot.json\n"
                ).encode()
            else:
                raw = ("synthetic " + name + "\n").encode()
            self.write(name, raw)
            files.append(producer.file_record(self.root, name, source=True))
        return {"schema": "xduckdb.source-snapshot/v1", "worker_commit": "a" * 40,
                "worker_tree": "b" * 40, "duckdb_commit": "c" * 40,
                "duckdb_tree": "d" * 40, "files": files}

    def cmake(self, change=""):
        """生成明确标记的合成 CMake 输出，不启动编译。"""
        self.write("build/CMakeCache.txt", (
            "CMAKE_BUILD_TYPE:STRING=Release\nBUILD_TESTING:BOOL=OFF\n"
            "BUILD_EXTENSIONS:STRING=parquet\nDUCKDB_EXPLICIT_VERSION:STRING=v2.0.0\n"
            "CMAKE_CACHE_MAJOR_VERSION:INTERNAL=3\nCMAKE_CACHE_MINOR_VERSION:INTERNAL=28\n"
            "CMAKE_CACHE_PATCH_VERSION:INTERNAL=3\n" + change).encode())
        self.write("build/CMakeFiles/3.28.3/CMakeCXXCompiler.cmake", (
            'set(CMAKE_CXX_COMPILER_ID "GNU")\n'
            'set(CMAKE_CXX_COMPILER_VERSION "13.2.0")\n').encode())
        return self.root / "build"

    def bundle(self):
        """生成含源码、材料、实际镜像文件的合成 tar 字节。"""
        source = self.snapshot()
        source_raw = producer.encode(source)
        snapshot_path = self.write("input/source-snapshot.json", source_raw)
        files = {path: ("runtime " + path).encode() for path in producer.RUNTIME}
        files.update({destination: (self.root / origin).read_bytes()
                      for destination, origin in producer.LICENSES.items()})
        files[producer.NOTICE] = (self.root / "THIRD_PARTY_NOTICES.md").read_bytes()
        records = {name: {"path": name, "bytes": len(raw), "sha256": producer.sha256(raw)}
                   for name, raw in files.items()}
        self.httpfs = mock.patch.multiple(
            producer, HTTPFS_OUTPUT=records["usr/local/lib/httpfs.duckdb_extension"]["sha256"],
            HTTPFS_BYTES=records["usr/local/lib/httpfs.duckdb_extension"]["bytes"])
        self.httpfs.start()
        self.addCleanup(self.httpfs.stop)
        sources = {item["path"]: item for item in source["files"]}
        material = {
            "schema": "xduckdb.build-materials/v1", "worker_commit": "a" * 40,
            "source_snapshot_sha256": producer.sha256(source_raw),
            "duckdb": {"commit": source["duckdb_commit"],
                       "patch_input_sha256": sources[producer.PATCH_INPUT]["sha256"],
                       "patch_sha256": sources[producer.PATCH]["sha256"],
                       "patched_source_sha256": producer.PATCH_OUTPUT_SHA256},
            "httpfs": {"commit": producer.HTTPFS_COMMIT, "url": producer.HTTPFS_URL,
                       "gzip_sha256": producer.HTTPFS_GZIP,
                       "output_sha256": producer.HTTPFS_OUTPUT},
            "build": producer.build_settings(self.cmake(), 2),
            "outputs": [records[name] for name in sorted(producer.RUNTIME)],
            "licenses": [records[name] for name in sorted(producer.LICENSES)],
        }
        files[producer.MATERIAL_DIR + "/source-snapshot.json"] = source_raw
        files[producer.MATERIAL_DIR + "/build-materials.json"] = producer.encode(material)
        identity = self.write("input/identity.json", producer.encode({
            "image_id": "sha256:" + "e" * 64, "worker_source_commit": "a" * 40,
            "worker_source_dirty": False}))
        fingerprints = self.write("input/fingerprints.txt", "".join(
            records[name]["sha256"] + "  /" + name + "\n"
            for name in sorted(producer.RUNTIME)).encode())
        return files, snapshot_path, identity, fingerprints

    def archive(self, files, extra=None):
        """写合成普通 tar；可添加一个特殊或重复成员作为反例。"""
        stream = io.BytesIO()
        with tarfile.open(fileobj=stream, mode="w", format=tarfile.USTAR_FORMAT) as archive:
            for name, raw in files.items():
                item = tarfile.TarInfo(name)
                item.size = len(raw)
                archive.addfile(item, io.BytesIO(raw))
            if extra is not None:
                archive.addfile(extra, io.BytesIO(b"x" * extra.size))
        return self.write("input/image.tar", stream.getvalue())

    def test_copy_full_closure_matches(self):
        value = self.snapshot()
        self.assertEqual(len(producer.verify_copy(self.root, value)), len(value["files"]))

    def test_copy_changed_file_rejected(self):
        value = self.snapshot()
        self.write("src/main.cpp", b"modified\n")
        with self.assertRaisesRegex(producer.MaterialError, "copy_content_mismatch"):
            producer.verify_copy(self.root, value)

    def test_copy_extra_and_missing_file_rejected(self):
        value = self.snapshot()
        self.write("src/untracked.cpp", b"extra\n")
        with self.assertRaisesRegex(producer.MaterialError, "copy_file_set_mismatch"):
            producer.verify_copy(self.root, value)
        value["files"] = [item for item in value["files"] if item["path"] != "LICENSE"]
        with self.assertRaisesRegex(producer.MaterialError, "missing_copy_inputs"):
            producer.verify_copy(self.root, value)

    def test_parent_link_not_followed(self):
        self.write("original/value", b"do not follow")
        os.symlink("original", self.root / "linked")
        with self.assertRaises(OSError):
            producer.file_record(self.root, "linked/value")

    def test_source_link_hashes_text_output_link_rejected(self):
        os.symlink("../outside", self.root / "link")
        result = producer.file_record(self.root, "link", source=True)
        self.assertEqual(result["mode"], "120000")
        self.assertEqual(result["sha256"], producer.sha256(b"../outside"))
        with self.assertRaisesRegex(producer.MaterialError, "linked_output"):
            producer.file_record(self.root, "link")

    def test_file_budget_and_fifo_rejected(self):
        self.write("large", b"1234")
        with self.assertRaisesRegex(producer.MaterialError, "file_budget"):
            producer.file_record(self.root, "large", 3)
        os.mkfifo(self.root / "fifo")
        with self.assertRaisesRegex(producer.MaterialError, "invalid_file"):
            producer.file_record(self.root, "fifo")

    def test_snapshot_record_invalid_shape_and_types(self):
        value = self.snapshot()
        for field, replacement in (("bytes", True), ("bytes", -1), ("bytes", producer.MAX_BLOB + 1),
                                   ("path", "../escape"), ("mode", "160000"),
                                   ("sha256", "0" * 64), ("git_oid", "mutable")):
            changed = copy.deepcopy(value)
            changed["files"][0][field] = replacement
            with self.subTest(field=field), self.assertRaises(producer.MaterialError):
                producer.snapshot_records(changed)

    def test_snapshot_duplicate_unsorted_and_total_budget(self):
        value = self.snapshot()
        value["files"].append(value["files"][0])
        with self.assertRaises(producer.MaterialError):
            producer.snapshot_records(value)
        value = self.snapshot()
        value["files"].reverse()
        with self.assertRaises(producer.MaterialError):
            producer.snapshot_records(value)
        value = self.snapshot()
        with mock.patch.object(producer, "MAX_TOTAL", 1), self.assertRaises(producer.MaterialError):
            producer.snapshot_records(value)

    def test_build_settings_observed_cache_and_compiler(self):
        settings = producer.build_settings(self.cmake(), 2)
        self.assertEqual(settings["tools"], {"cmake": "3.28.3", "cxx": "GNU 13.2.0"})
        self.assertFalse(settings["build_testing"])

    def test_build_settings_duplicate_wrong_and_missing(self):
        for text in ("BUILD_TESTING:BOOL=ON\n", "BUILD_EXTENSIONS:STRING=json\n"):
            with self.subTest(text=text), self.assertRaisesRegex(
                    producer.MaterialError, "duplicate_cmake_setting"):
                producer.build_settings(self.cmake(text), 2)
        build = self.cmake()
        raw = (build / "CMakeCache.txt").read_bytes().replace(b"Release", b"Debug")
        (build / "CMakeCache.txt").write_bytes(raw)
        with self.assertRaisesRegex(producer.MaterialError, "build_setting_mismatch"):
            producer.build_settings(build, 2)

    def test_build_jobs_bool_zero_over_budget(self):
        for jobs in (True, 0, 21):
            with self.subTest(jobs=jobs), self.assertRaisesRegex(
                    producer.MaterialError, "invalid_build_jobs"):
                producer.build_settings(self.root, jobs)

    def test_compiler_identity_diagnostic_not_accepted(self):
        build = self.cmake()
        self.write("build/CMakeFiles/3.28.3/CMakeCXXCompiler.cmake",
                   b'set(CMAKE_CXX_COMPILER_ID "SYNTHETIC PRIVATE")\n')
        with self.assertRaisesRegex(producer.MaterialError, "invalid_compiler_version"):
            producer.build_settings(build, 2)

    def test_measure_snapshot_digest_fails_before_outputs(self):
        source = self.write("snapshot.json", b"{}")
        with self.assertRaisesRegex(producer.MaterialError, "snapshot_digest_mismatch"):
            producer.measure(self.root, self.root, source, "f" * 64, self.root, self.root, 2)

    def test_measure_actual_patch_mismatch_rejected(self):
        value = self.snapshot()
        source = self.write("snapshot.json", producer.encode(value))
        build = self.cmake()
        self.write("build/" + producer.PATCH_OUTPUT, b"not the actual expected patch")
        with self.assertRaisesRegex(producer.MaterialError, "patched_build_output_mismatch"):
            producer.measure(self.root, build, source, producer.sha256(source.read_bytes()),
                             self.root, self.root, 2)

    def test_measure_missing_actual_patch_not_replayed(self):
        value = self.snapshot()
        source = self.write("snapshot.json", producer.encode(value))
        with self.assertRaises(FileNotFoundError):
            producer.measure(self.root, self.cmake(), source, producer.sha256(source.read_bytes()),
                             self.root, self.root, 2)

    def test_measure_positive_reads_actual_synthetic_outputs(self):
        """正例保留真实磁盘读取，仅替换公开固定二进制摘要为合成输入摘要。"""
        value = self.snapshot()
        source = self.write("snapshot.json", producer.encode(value))
        build = self.cmake()
        patched = self.write("build/" + producer.PATCH_OUTPUT, b"synthetic patched build output")
        compressed = self.write("httpfs.gz", b"synthetic compressed")
        extension = self.write("httpfs", b"synthetic extension")
        for destination in producer.RUNTIME.values():
            if destination:
                self.write("build/" + destination, b"synthetic runtime " + destination.encode())
        with mock.patch.object(producer, "PATCH_OUTPUT_SHA256", producer.sha256(patched.read_bytes())), \
                mock.patch.object(producer, "HTTPFS_GZIP", producer.sha256(compressed.read_bytes())), \
                mock.patch.object(producer, "HTTPFS_OUTPUT", producer.sha256(extension.read_bytes())), \
                mock.patch.object(producer, "HTTPFS_BYTES", extension.stat().st_size):
            result = producer.measure(self.root, build, source, producer.sha256(source.read_bytes()),
                                      compressed, extension, 2)
        material = json.loads(result["build-materials.json"])
        self.assertEqual(len(material["outputs"]), 3)
        self.assertEqual(len(material["licenses"]), 2)
        self.assertEqual(material["duckdb"]["patched_source_sha256"],
                         producer.sha256(patched.read_bytes()))
        self.assertEqual(result["source-snapshot.json"], source.read_bytes())
        self.assertNotIn("image_id", material)

    def test_bind_valid_content_and_no_self_reference(self):
        files, source, identity, fingerprints = self.bundle()
        result = producer.bind(self.archive(files), source, identity, fingerprints)
        receipt = json.loads(result["image-binding.json"])
        self.assertEqual(receipt["schema"], "xduckdb.image-material-binding/v1")
        self.assertEqual(receipt["materials_sha256"], producer.sha256(result["build-materials.json"]))
        self.assertNotIn("image_id", json.loads(result["build-materials.json"]))

    def test_bind_output_changed_after_measurement(self):
        files, source, identity, fingerprints = self.bundle()
        files[next(iter(producer.RUNTIME))] += b"changed"
        with self.assertRaisesRegex(producer.MaterialError, "image_output_mismatch"):
            producer.bind(self.archive(files), source, identity, fingerprints)

    def test_bind_rejects_source_and_settings_claim_mutations(self):
        files, source, identity, fingerprints = self.bundle()
        name = producer.MATERIAL_DIR + "/build-materials.json"
        baseline = json.loads(files[name])
        for key, replacement in (("duckdb", {}), ("httpfs", {}), ("build", {})):
            material = copy.deepcopy(baseline)
            material[key] = replacement
            files[name] = producer.encode(material)
            with self.subTest(key=key), self.assertRaises(producer.MaterialError):
                producer.bind(self.archive(files), source, identity, fingerprints)

    def test_bind_notice_changed_or_missing(self):
        files, source, identity, fingerprints = self.bundle()
        files[producer.NOTICE] += b"changed"
        with self.assertRaisesRegex(producer.MaterialError, "image_license_mismatch"):
            producer.bind(self.archive(files), source, identity, fingerprints)
        del files[producer.NOTICE]
        with self.assertRaisesRegex(producer.MaterialError, "missing_archive_member"):
            producer.bind(self.archive(files), source, identity, fingerprints)

    def test_bind_snapshot_raw_bytes_changed(self):
        files, source, identity, fingerprints = self.bundle()
        files[producer.MATERIAL_DIR + "/source-snapshot.json"] += b" "
        with self.assertRaisesRegex(producer.MaterialError, "image_snapshot_mismatch"):
            producer.bind(self.archive(files), source, identity, fingerprints)

    def test_bind_identity_commit_dirty_tag_rejected(self):
        files, source, identity, fingerprints = self.bundle()
        base = json.loads(identity.read_bytes())
        for key, replacement in (("worker_source_commit", "f" * 40),
                                 ("worker_source_dirty", True), ("worker_source_dirty", 0),
                                 ("image_id", "mutable:tag"), ("image_id", "sha256:" + "0" * 64)):
            changed = dict(base, **{key: replacement})
            identity.write_bytes(producer.encode(changed))
            with self.subTest(key=key), self.assertRaises(producer.MaterialError):
                producer.bind(self.archive(files), source, identity, fingerprints)

    def test_bind_fingerprints_mismatch(self):
        files, source, identity, fingerprints = self.bundle()
        fingerprints.write_bytes(fingerprints.read_bytes().replace(
            producer.sha256(files[next(iter(producer.RUNTIME))]).encode(), b"f" * 64))
        with self.assertRaisesRegex(producer.MaterialError, "fingerprint_mismatch"):
            producer.bind(self.archive(files), source, identity, fingerprints)

    def test_archive_duplicate_unknown_link_rejected(self):
        files = self.bundle()[0]
        for name, kind in ((next(iter(files)), tarfile.REGTYPE),
                           ("../escape", tarfile.REGTYPE), ("unknown", tarfile.REGTYPE),
                           ("link", tarfile.SYMTYPE), ("hardlink", tarfile.LNKTYPE)):
            item = tarfile.TarInfo(name)
            item.type = kind
            item.linkname = "target" if kind != tarfile.REGTYPE else ""
            with self.subTest(name=name), self.assertRaises(producer.MaterialError):
                producer.read_image_archive(self.archive(files, item))

    def test_archive_budget_and_link_input_rejected(self):
        file = self.archive(self.bundle()[0])
        with mock.patch.object(producer, "MAX_TOTAL", 1), self.assertRaises(producer.MaterialError):
            producer.read_image_archive(file)
        link = self.root / "archive-link"
        os.symlink(str(file), link)
        with self.assertRaises(OSError):
            producer.read_image_archive(link)

    def test_json_strict_duplicate_and_constants(self):
        for raw in (b'{"a":1,"a":2}', b'{"x":NaN}', b'{"x":Infinity}', b"[]"):
            with self.subTest(raw=raw), self.assertRaises(producer.MaterialError):
                producer.strict_document(raw)

    def test_output_dry_run_and_refuse_overwrite(self):
        directory = self.root / "output"
        producer.publish(directory, {"materials.json": b"{}"}, False)
        self.assertFalse(directory.exists())
        producer.publish(directory, {"materials.json": b"{}"}, True)
        with self.assertRaisesRegex(producer.MaterialError, "output_exists"):
            producer.publish(directory, {"materials.json": b"overwrite"}, True)
        self.assertEqual((directory / "materials.json").read_bytes(), b"{}")

    def test_output_directory_link_rejected(self):
        os.symlink(str(self.root), self.root / "output")
        with self.assertRaisesRegex(producer.MaterialError, "linked_output_directory"):
            producer.publish(self.root / "output", {"x": b"x"}, True)

    def test_output_payload_budget_checked_before_mkdir(self):
        directory = self.root / "output"
        with mock.patch.object(producer, "MAX_JSON", 1), self.assertRaisesRegex(
                producer.MaterialError, "output_budget"):
            producer.publish(directory, {"x.json": b"{}"}, True)
        self.assertFalse(directory.exists())

    def test_cli_unknown_error_redacted(self):
        output = io.StringIO()
        argv = ["producer", "snapshot", "--repository", "synthetic",
                "--commit", "a" * 40, "--output-dir", "synthetic", "--dry-run"]
        with mock.patch.object(sys, "argv", argv), mock.patch.object(sys, "stdout", output), \
                mock.patch.object(producer, "git_read", side_effect=OSError("SYNTHETIC_PRIVATE_MARKER")):
            code = producer.main()
        self.assertEqual(code, 2)
        self.assertNotIn("SYNTHETIC_PRIVATE_MARKER", output.getvalue())

    def test_cli_dirty_source_rejected_without_publication(self):
        output = io.StringIO()
        argv = ["producer", "snapshot", "--repository", "synthetic",
                "--commit", "a" * 40, "--output-dir", "synthetic", "--apply"]
        with mock.patch.object(sys, "argv", argv), mock.patch.object(sys, "stdout", output), \
                mock.patch.object(producer, "git_read", side_effect=[b"a" * 40 + b"\n", b" M dirty"]), \
                mock.patch.object(producer, "publish") as publish:
            code = producer.main()
        self.assertEqual(code, 1)
        publish.assert_not_called()

    def test_process_timeout_and_short_read(self):
        selector = mock.MagicMock()
        selector.__enter__.return_value = selector
        selector.select.return_value = [1]
        stream = mock.Mock()
        with mock.patch.object(producer.selectors, "DefaultSelector", return_value=selector), \
                mock.patch.object(producer.os, "read", return_value=b""):
            with self.assertRaisesRegex(producer.MaterialError, "process_short_read"):
                producer.read_process(stream, 1, producer.time.monotonic() + 1, True)
            with self.assertRaisesRegex(producer.MaterialError, "process_timeout"):
                producer.read_process(stream, 1, 0, True)

    def test_workflow_and_docker_material_target_contract(self):
        """默认镜像不要求快照；CI材料目标必须显式测量并归档三份新成员。"""
        root = Path(__file__).resolve().parents[1]
        docker = (root / "Dockerfile").read_text()
        workflow = (root / ".github/workflows/build.yml").read_text()
        producer.validate_dockerfile_arg_scope(docker.encode())
        self.assertIn("FROM build AS build-materials", docker)
        self.assertIn("COPY build-context/source-snapshot.json /build-context/source-snapshot.json", docker)
        self.assertIn("--snapshot /build-context/source-snapshot.json", docker)
        self.assertNotIn("--mount=type=secret,id=source_snapshot", docker)
        self.assertTrue(docker.rstrip().endswith("FROM runtime-base AS runtime"))
        self.assertIn('runtime_build_materials.py measure', docker)
        self.assertIn('--target runtime-with-materials', workflow)
        self.assertIn('--build-arg "SOURCE_SNAPSHOT_SHA256=$SOURCE_SNAPSHOT_SHA256"', workflow)
        self.assertIn('cp "$OUT_DIR/source-input/source-snapshot.json" build-context/source-snapshot.json', workflow)
        self.assertNotIn('--secret "id=source_snapshot', workflow)
        self.assertIn('runtime_build_materials.py snapshot', workflow)
        self.assertIn('runtime_build_materials.py bind', workflow)
        self.assertIn('--entrypoint /usr/bin/timeout "$IMAGE_ID" 120 /bin/tar', workflow)
        self.assertIn("--format=ustar", workflow)
        for member in ("source-snapshot.json", "build-materials.json", "image-binding.json"):
            self.assertIn("test/localrun/ci-final-image-supply-chain/" + member, workflow)
        for destination, origin in producer.LICENSES.items():
            self.assertIn("/" + destination, docker)
            self.assertIn("/src/" + origin, docker)


    def test_material_transport_rejects_oversized_secret(self):
        """3.99 MiB 快照不能通过 BuildKit 500 KiB secret 上限传输。"""
        with self.assertRaisesRegex(producer.MaterialError, "source_snapshot_secret_too_large"):
            producer.validate_dockerfile_material_transport(
                b"RUN --mount=type=secret,id=source_snapshot python3 measure\n")
        with self.assertRaisesRegex(producer.MaterialError, "missing_material_snapshot_copy"):
            producer.validate_dockerfile_material_transport(b"FROM build AS materials\n")
        producer.validate_dockerfile_material_transport(
            b"COPY build-context/source-snapshot.json /build-context/source-snapshot.json\n"
            b"RUN python3 measure --snapshot /build-context/source-snapshot.json\n")

    def test_docker_arg_scope_allows_inheritance_from_base_stage(self):
        """基础 stage 的 ARG 可被子 stage 继承，重复声明也继续有效。"""
        valid = b"""
FROM base AS build
ARG BUILD_JOBS=2
RUN echo "$BUILD_JOBS"

FROM build AS materials
ARG BUILD_JOBS=2
RUN echo "$BUILD_JOBS"
"""
        producer.validate_dockerfile_arg_scope(valid)
        # 只删除子 stage 的重复声明，保留基础 stage 声明，验证继承即可。
        inherited = valid.replace(
            b"FROM build AS materials\nARG BUILD_JOBS=2\n",
            b"FROM build AS materials\n")
        producer.validate_dockerfile_arg_scope(inherited)

    def test_docker_arg_scope_rejects_unrelated_and_global_args(self):
        """无关 stage 与首个 FROM 前的全局 ARG 不能直接用于构建指令。"""
        unrelated = b"""
FROM base AS build
ARG BUILD_JOBS=2
RUN echo "$BUILD_JOBS"

FROM other AS materials
RUN echo "$BUILD_JOBS"
"""
        with self.assertRaisesRegex(producer.MaterialError, "docker_arg_scope_missing"):
            producer.validate_dockerfile_arg_scope(unrelated)

        global_arg = b"""
ARG BUILD_JOBS=2
FROM base AS build
RUN echo "$BUILD_JOBS"
"""
        with self.assertRaisesRegex(producer.MaterialError, "docker_arg_scope_missing"):
            producer.validate_dockerfile_arg_scope(global_arg)

    def test_docker_env_scope_is_inherited_from_base_stage(self):
        """基础 stage 的 ENV 与 ARG 一样会被后续子 stage 继承。"""
        valid = b"""
FROM base AS build
ENV XDUCKDB_MODE=release
RUN echo "$XDUCKDB_MODE"

FROM build AS materials
RUN echo "$XDUCKDB_MODE"
"""
        producer.validate_dockerfile_arg_scope(valid)

    def test_docker_arg_scope_rejects_unknown_declaration_shape(self):
        """异常 ARG 名称不能被当成有效作用域声明。"""
        with self.assertRaisesRegex(producer.MaterialError, "invalid_docker_arg"):
            producer.validate_dockerfile_arg_scope(b"FROM base\nARG 1BAD=2\n")


if __name__ == "__main__":
    unittest.main()
