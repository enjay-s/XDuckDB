#!/usr/bin/env python3
"""生成源码快照、构建实测材料与镜像外部回执；不生成或改写 SPDX。

三个子命令均要求先同参 --dry-run，再 --apply。快照来自固定 Git 对象；
构建阶段重新读取实际 COPY 文件；绑定阶段只消费不可变镜像导出的有界 tar。
成功仅表示材料一致，不认证构建者、签名、许可证完整性或漏洞覆盖。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import selectors
import stat
import subprocess
import sys
import tarfile
import time
from pathlib import Path

if __package__:
    from . import final_image_runtime_sbom_gate as bounded
else:
    import final_image_runtime_sbom_gate as bounded


MAX_JSON = 8 * 1024 * 1024
MAX_BLOB = 64 * 1024 * 1024
MAX_TOTAL = 512 * 1024 * 1024
MAX_FILES = 25000
DUCKDB = "third_party/duckdb"
PATCH_INPUT = DUCKDB + "/src/storage/standard_buffer_manager.cpp"
PATCH = "cmake/patches/duckdb-buffer-allocator.patch"
PATCH_OUTPUT = "third_party/duckdb/src/storage/xduckdb_standard_buffer_manager.cpp"
PATCH_OUTPUT_SHA256 = "ac31b8e62abb20a28b180b62e0cb174f5903ce16e31eec9199e7bccf41522009"
BASE_IMAGE = "ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2"
HTTPFS_URL = "https://extensions.duckdb.org/v2.0.0/linux_amd64/httpfs.duckdb_extension.gz"
HTTPFS_COMMIT = "77392a72077a85897db2519fae11e2c0da972b8a"
HTTPFS_GZIP = "ee6c7d7e60a5da1b6f6bf6156b4298b55ddce0496a5bfe628bd6ab6d47eb8e3e"
HTTPFS_OUTPUT = "77e6c429aa04f25da7962572f12b19113e0ce46080fa1365ad66017aadcdb68d"
HTTPFS_BYTES = 26929718
RUNTIME = {
    "usr/local/bin/xduckdb-local-worker": "xduckdb-local-worker",
    "usr/local/lib/libduckdb.so": "third_party/duckdb/src/libduckdb.so",
    "usr/local/lib/httpfs.duckdb_extension": None,
}
LICENSES = {
    "usr/share/licenses/xduckdb/LICENSE": "LICENSE",
    "usr/share/licenses/duckdb/LICENSE": DUCKDB + "/LICENSE",
}
NOTICE = "usr/share/licenses/xduckdb/THIRD_PARTY_NOTICES.md"
MATERIAL_DIR = "usr/share/xduckdb"
COPY_FILES = {
    "CMakeLists.txt", "Dockerfile", ".dockerignore", "LICENSE", "THIRD_PARTY_NOTICES.md",
    "tests/runtime_build_materials.py", "tests/final_image_runtime_sbom_gate.py",
}
# CI 在 Dockerfile 外生成的大体积快照只进入材料阶段；它不是源码 COPY 闭包的一部分。
MATERIAL_INPUT_FILE = "build-context/source-snapshot.json"
MATERIAL_SNAPSHOT_PATH = "/build-context/source-snapshot.json"
COPY_DIRS = ("cmake", "src", DUCKDB)
DOCKERFILE = "Dockerfile"


class MaterialError(ValueError):
    """只返回固定错误类别，不泄漏文件正文、主机路径或子进程诊断。"""


def require(value, category):
    """不完整、未知或冲突的材料直接失败关闭。"""
    if not value:
        raise MaterialError(category)


def sha256(raw):
    """摘要固定原始字节，不对材料重新序列化后再比较。"""
    return hashlib.sha256(raw).hexdigest()


def encode(value):
    """材料使用确定性 UTF-8 JSON，不包含绝对路径和动态环境。"""
    return (json.dumps(value, sort_keys=True, ensure_ascii=False,
                       separators=(",", ":")) + "\n").encode()


def read_json(path):
    """复用产品有界读取与严格 JSON 合同。"""
    return bounded.read_limited_json(path, MAX_JSON)


def relative(name):
    """源码和 tar 路径必须规范、相对且不包含控制字符。"""
    require(isinstance(name, str) and 0 < len(name) <= 4096 and "\\" not in name
            and all(32 <= ord(c) != 127 for c in name)
            and all(part not in ("", ".", "..") for part in name.split("/")), "unsafe_path")
    return name


def hexadecimal(value, size):
    """拒绝非标准或全零提交及摘要。"""
    require(isinstance(value, str) and re.fullmatch("[0-9a-f]{" + str(size) + "}", value)
            and value != "0" * size, "invalid_digest")
    return value


def read_process(stream, limit, deadline, exact=False):
    """累计截止时间内有界读取管道；精确模式用于 Git batch。"""
    result = bytearray()
    with selectors.DefaultSelector() as selector:
        selector.register(stream, selectors.EVENT_READ)
        while len(result) < limit:
            remaining = deadline - time.monotonic()
            require(remaining > 0 and selector.select(remaining), "process_timeout")
            chunk = os.read(stream.fileno(), min(65536, limit - len(result)))
            if not chunk:
                require(not exact, "process_short_read")
                break
            result.extend(chunk)
    return bytes(result)


def git_read(repository, arguments, limit):
    """Git 子进程不回显 stderr，限制时间和输出，不读取凭据配置。"""
    env = dict(os.environ, GIT_NO_REPLACE_OBJECTS="1", GIT_OPTIONAL_LOCKS="0")
    with subprocess.Popen(["git", "-C", str(repository)] + arguments,
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env) as process:
        try:
            deadline = time.monotonic() + 120
            raw = read_process(process.stdout, limit + 1, deadline)
            require(len(raw) <= limit, "git_output_budget")
            require(process.wait(timeout=max(0.01, deadline - time.monotonic())) == 0,
                    "git_read_failed")
            return raw
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)


def inventory(repository, commit, prefix=""):
    """读取完整树及 blob，子模块单独读取；Git SHA1 与内容 SHA256 同时核验。"""
    hexadecimal(commit, 40)
    require(git_read(repository, ["cat-file", "-t", commit], 32) == b"commit\n", "not_commit")
    tree = git_read(repository, ["rev-parse", commit + "^{tree}"], 64).strip().decode("ascii")
    hexadecimal(tree, 40)
    listing = git_read(repository, ["ls-tree", "-r", "-l", "-z", commit], 4 * 1024 * 1024)
    records, link = [], None
    for row in listing.split(b"\0"):
        if not row:
            continue
        meta, sep, name = row.partition(b"\t")
        fields = meta.split()
        require(sep and len(fields) == 4, "invalid_tree")
        mode, kind, oid, size = [part.decode("ascii") for part in fields]
        name = relative(name.decode("utf-8"))
        hexadecimal(oid, 40)
        if mode == "160000":
            require(not prefix and name == DUCKDB and kind == "commit" and link is None,
                    "unsupported_gitlink")
            link = oid
            continue
        require(kind == "blob" and mode in ("100644", "100755", "120000")
                and size.isdigit() and int(size) <= MAX_BLOB, "invalid_blob")
        records.append({"path": prefix + name, "mode": mode, "git_oid": oid, "bytes": int(size)})
    require(0 < len(records) <= MAX_FILES
            and sum(item["bytes"] for item in records) <= MAX_TOTAL, "source_budget")
    env = dict(os.environ, GIT_NO_REPLACE_OBJECTS="1", GIT_OPTIONAL_LOCKS="0")
    with subprocess.Popen(["git", "-C", str(repository), "cat-file", "--batch"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, env=env, bufsize=0) as process:
        try:
            deadline = time.monotonic() + 120
            for item in records:
                request = (item["git_oid"] + "\n").encode()
                require(process.stdin.write(request) == len(request), "git_write_failed")
                header = "{} blob {}\n".format(item["git_oid"], item["bytes"]).encode()
                require(read_process(process.stdout, len(header), deadline, True) == header,
                        "git_blob_identity")
                content = hashlib.sha256()
                identity = hashlib.sha1(("blob " + str(item["bytes"]) + "\0").encode())
                remaining = item["bytes"]
                while remaining:
                    raw = read_process(process.stdout, min(65536, remaining), deadline, True)
                    content.update(raw)
                    identity.update(raw)
                    remaining -= len(raw)
                require(read_process(process.stdout, 1, deadline, True) == b"\n"
                        and identity.hexdigest() == item["git_oid"], "git_blob_identity")
                item["sha256"] = content.hexdigest()
            process.stdin.close()
            require(process.wait(timeout=5) == 0, "git_read_failed")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
    return tree, records, link


def snapshot(repository, commit):
    """快照只从指定提交生成，不从 dirty 工作树拼装 Git 内容。"""
    tree, files, link = inventory(repository, commit)
    require(link is not None, "missing_duckdb_gitlink")
    duck_tree, duck_files, nested = inventory(repository / DUCKDB, link, DUCKDB + "/")
    require(nested is None, "unsupported_gitlink")
    files = sorted(files + duck_files, key=lambda item: item["path"])
    require(len(files) <= MAX_FILES and sum(item["bytes"] for item in files) <= MAX_TOTAL,
            "source_budget")
    return {"schema": "xduckdb.source-snapshot/v1", "worker_commit": commit, "worker_tree": tree,
            "duckdb_commit": link, "duckdb_tree": duck_tree, "files": files}


def snapshot_records(value):
    """严格核对完整快照形状、排序、模式、大小与摘要。"""
    require(isinstance(value, dict) and set(value) == {
        "schema", "worker_commit", "worker_tree", "duckdb_commit", "duckdb_tree", "files"
    } and value["schema"] == "xduckdb.source-snapshot/v1", "invalid_snapshot")
    # 材料合同只接受由固定 Git 对象生成的快照；拒绝伪造的全零身份。
    for field in ("worker_commit", "worker_tree", "duckdb_commit", "duckdb_tree"):
        hexadecimal(value[field], 40)
    items = value["files"]
    require(isinstance(items, list) and 0 < len(items) <= MAX_FILES, "source_budget")
    result, total = {}, 0
    for item in items:
        require(isinstance(item, dict) and set(item) == {
            "path", "mode", "git_oid", "bytes", "sha256"}, "invalid_source_record")
        name = relative(item["path"])
        require(name not in result and item["mode"] in ("100644", "100755", "120000"),
                "invalid_source_record")
        require(type(item["bytes"]) is int and 0 <= item["bytes"] <= MAX_BLOB, "source_budget")
        hexadecimal(item["git_oid"], 40)
        hexadecimal(item["sha256"], 64)
        result[name] = item
        total += item["bytes"]
    require(list(result) == sorted(result) and total <= MAX_TOTAL, "source_budget")
    return result


def file_record(root, name, limit=MAX_TOTAL, source=False):
    """按目录句柄读取，不跟随父目录链接；源码链接仅哈希链接文字。"""
    relative(name)
    parts = name.split("/")
    directory = os.open(root, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        for part in parts[:-1]:
            child = os.open(part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=directory)
            os.close(directory)
            directory = child
        before = os.stat(parts[-1], dir_fd=directory, follow_symlinks=False)
        require(0 <= before.st_size <= limit, "file_budget")
        if stat.S_ISLNK(before.st_mode):
            require(source, "linked_output")
            raw = os.fsencode(os.readlink(parts[-1], dir_fd=directory))
            content = sha256(raw)
            identity = hashlib.sha1(("blob " + str(len(raw)) + "\0").encode() + raw).hexdigest()
            size, mode = len(raw), "120000"
            after = os.stat(parts[-1], dir_fd=directory, follow_symlinks=False)
        else:
            fd = os.open(parts[-1], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)
            with os.fdopen(fd, "rb") as stream:
                before = os.fstat(stream.fileno())
                require(stat.S_ISREG(before.st_mode) and before.st_size <= limit, "invalid_file")
                content_hash = hashlib.sha256()
                oid_hash = hashlib.sha1(("blob " + str(before.st_size) + "\0").encode())
                size = 0
                while True:
                    raw = stream.read(min(65536, limit + 1 - size))
                    if not raw:
                        break
                    size += len(raw)
                    require(size <= limit, "file_budget")
                    content_hash.update(raw)
                    oid_hash.update(raw)
                after = os.fstat(stream.fileno())
            content, identity = content_hash.hexdigest(), oid_hash.hexdigest()
            mode = "100755" if before.st_mode & 0o111 else "100644"
        require(size == before.st_size and all(getattr(before, field) == getattr(after, field)
                for field in ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns")),
                "file_changed_during_read")
    finally:
        os.close(directory)
    result = {"path": name, "bytes": size, "sha256": content}
    if source:
        result.update(mode=mode, git_oid=identity)
    return result


def copied(name):
    """只定义 Dockerfile 实际复制的闭包，其余全树文件仍保留在快照中。"""
    return name in COPY_FILES or any(name.startswith(prefix + "/") for prefix in COPY_DIRS)


def validate_dockerfile_material_transport(raw):
    """材料快照超过 BuildKit secret 500 KiB 限制时必须走显式 COPY 输入。"""
    require(b"--mount=type=secret,id=source_snapshot" not in raw,
            "source_snapshot_secret_too_large")
    expected_copy = ("COPY " + MATERIAL_INPUT_FILE + " " + MATERIAL_SNAPSHOT_PATH).encode()
    require(expected_copy in raw,
            "missing_material_snapshot_copy")
    expected_snapshot_arg = ("--snapshot " + MATERIAL_SNAPSHOT_PATH).encode()
    require(expected_snapshot_arg in raw,
            "missing_material_snapshot_path")


def validate_dockerfile_arg_scope(raw):
    """按 Dockerfile stage 继承规则校验变量引用。

    首个 ``FROM`` 之前的全局 ARG 不会自动进入构建阶段；在基础 stage 内声明的
    ARG/ENV 会被以该 stage 为基础的后续 stage 继承，无关 stage 不能访问。
    此检查把未定义变量提前到材料测量 Gate，避免空字符串直到整数合同或编译
    命令才暴露。RUN 内由 shell 循环或赋值产生的局部变量不属于 Docker ARG。
    """
    require(len(raw) <= MAX_JSON, "dockerfile_budget")
    text = raw.decode("utf-8")
    instructions, continuation = [], []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if line.endswith("\\"):
            continuation.append(line[:-1].rstrip())
            continue
        continuation.append(line)
        instructions.append(" ".join(part for part in continuation if part))
        continuation = []
    require(not continuation, "invalid_dockerfile_continuation")

    stage_args = set()
    declared_stages = {}
    current_stage = None
    for instruction in instructions:
        if not instruction or instruction.startswith("#"):
            continue
        keyword, _, body = instruction.partition(" ")
        keyword = keyword.upper()
        if keyword == "FROM":
            tokens = [token for token in body.split() if not token.startswith("--")]
            base_stage = tokens[0] if tokens else ""
            stage_name = base_stage
            if len(tokens) >= 3 and tokens[1].upper() == "AS":
                stage_name = tokens[2]
            stage_args = set(declared_stages.get(base_stage, set()))
            current_stage = stage_name
            declared_stages[stage_name] = set(stage_args)
            continue
        if keyword == "ARG":
            for declaration in body.split():
                name = declaration.split("=", 1)[0]
                require(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name), "invalid_docker_arg")
                stage_args.add(name)
                if current_stage is not None:
                    declared_stages[current_stage].add(name)
            continue
        if keyword == "ENV":
            for declaration in body.split():
                name = declaration.split("=", 1)[0]
                require(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name), "invalid_docker_env")
                stage_args.add(name)
                if current_stage is not None:
                    declared_stages[current_stage].add(name)
            continue

        shell_locals = set()
        if keyword == "RUN":
            shell_locals.update(re.findall(r"(?:^|[\s;&|])for\s+([A-Za-z_][A-Za-z0-9_]*)\s+in\b", body))
            shell_locals.update(re.findall(r"(?:^|[\s;&|])([A-Za-z_][A-Za-z0-9_]*)=", body))
        for match in re.finditer(r"\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))", body):
            name = match.group(1) or match.group(2)
            require(name in shell_locals or name in stage_args, "docker_arg_scope_missing")
    return None


def verify_copy(root, source):
    """逐字节核对 COPY 闭包并拒绝额外文件；不遍历链接目标。"""
    records = snapshot_records(source)
    expected = {name for name in records if copied(name)}
    require(COPY_FILES.issubset(expected), "missing_copy_inputs")
    actual = set(COPY_FILES)
    for prefix in COPY_DIRS:
        base = root / prefix
        require(base.is_dir() and not base.is_symlink(), "invalid_copy_directory")
        for directory, dirs, files in os.walk(base, followlinks=False):
            require(len(actual) <= MAX_FILES, "source_budget")
            for name in list(dirs):
                candidate = Path(directory) / name
                if candidate.is_symlink():
                    files.append(name)
                    dirs.remove(name)
                elif name in (".git", "__pycache__"):
                    dirs.remove(name)
            for name in files:
                if name == ".git":
                    continue
                actual.add((Path(directory) / name).relative_to(root).as_posix())
    require(actual == expected, "copy_file_set_mismatch")
    for name in sorted(expected):
        require(file_record(root, name, MAX_BLOB, True) == records[name], "copy_content_mismatch")
    return records


def build_settings(build_dir, jobs):
    """从真实 CMake cache 与编译器配置读取构建设置，不把 CLI 常量当观测值。"""
    require(type(jobs) is int and 1 <= jobs <= 20, "invalid_build_jobs")
    raw = bounded.read_limited_bytes(build_dir / "CMakeCache.txt", MAX_JSON).decode("utf-8")
    cache = {}
    for line in raw.splitlines():
        match = re.fullmatch(r"([A-Za-z0-9_]+):[^=]+=(.*)", line)
        if match:
            require(match[1] not in cache, "duplicate_cmake_setting")
            cache[match[1]] = match[2]
    expected = {"CMAKE_BUILD_TYPE": "Release", "BUILD_TESTING": "OFF",
                "BUILD_EXTENSIONS": "parquet", "DUCKDB_EXPLICIT_VERSION": "v2.0.0"}
    require(all(cache.get(key) == value for key, value in expected.items()), "build_setting_mismatch")
    version = ".".join(cache.get("CMAKE_CACHE_" + part + "_VERSION", "")
                       for part in ("MAJOR", "MINOR", "PATCH"))
    require(re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version), "invalid_cmake_version")
    compiler_file = build_dir / "CMakeFiles" / version / "CMakeCXXCompiler.cmake"
    compiler = bounded.read_limited_bytes(compiler_file, MAX_JSON).decode("utf-8")
    tools = {}
    for key in ("ID", "VERSION"):
        matches = re.findall(r'^set\(CMAKE_CXX_COMPILER_' + key + r' "([^"\n]+)"\)$',
                             compiler, re.MULTILINE)
        require(len(matches) == 1 and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+-]{0,63}",
                                                  matches[0]), "invalid_compiler_version")
        tools[key] = matches[0]
    return {"configuration": "Release", "build_testing": False, "extensions": ["parquet"],
            "duckdb_version": "v2.0.0", "platform": "linux_amd64", "base_image": BASE_IMAGE,
            "build_jobs": jobs, "tools": {"cmake": version,
                                         "cxx": tools["ID"] + " " + tools["VERSION"]}}


def measure(root, build_dir, snapshot_path, expected_digest, gzip_path, extension_path, jobs):
    """仅在真实构建后测量；补丁摘要读取 CMake 实际生成文件，不重放替代。"""
    raw = bounded.read_limited_bytes(snapshot_path, MAX_JSON)
    require(sha256(raw) == hexadecimal(expected_digest, 64), "snapshot_digest_mismatch")
    source = strict_document(raw)
    docker_raw = bounded.read_limited_bytes(root / DOCKERFILE, MAX_JSON)
    validate_dockerfile_arg_scope(docker_raw)
    validate_dockerfile_material_transport(docker_raw)
    records = verify_copy(root, source)
    require(os.uname().sysname == "Linux" and os.uname().machine == "x86_64",
            "unsupported_platform")
    settings = build_settings(build_dir, jobs)
    patched = file_record(build_dir, PATCH_OUTPUT, MAX_BLOB)
    require(patched["sha256"] == PATCH_OUTPUT_SHA256, "patched_build_output_mismatch")
    compressed = file_record(gzip_path.parent, gzip_path.name, MAX_BLOB)
    extension = file_record(extension_path.parent, extension_path.name, MAX_BLOB)
    require(compressed["sha256"] == HTTPFS_GZIP and extension["sha256"] == HTTPFS_OUTPUT
            and extension["bytes"] == HTTPFS_BYTES, "httpfs_material_mismatch")
    outputs = []
    for destination, origin in sorted(RUNTIME.items()):
        item = dict(extension) if origin is None else file_record(build_dir, origin)
        item["path"] = destination
        require(item["bytes"] > 0, "empty_runtime")
        outputs.append(item)
    licenses = []
    for destination, origin in sorted(LICENSES.items()):
        item = {field: records[origin][field] for field in ("bytes", "sha256")}
        item["path"] = destination
        licenses.append(item)
    material = {
        "schema": "xduckdb.build-materials/v1", "worker_commit": source["worker_commit"],
        "source_snapshot_sha256": sha256(raw),
        "duckdb": {"commit": source["duckdb_commit"],
                   "patch_input_sha256": records[PATCH_INPUT]["sha256"],
                   "patch_sha256": records[PATCH]["sha256"],
                   "patched_source_sha256": patched["sha256"]},
        "httpfs": {"commit": HTTPFS_COMMIT, "url": HTTPFS_URL,
                   "gzip_sha256": compressed["sha256"],
                   "output_sha256": extension["sha256"]},
        "build": settings, "outputs": outputs, "licenses": licenses,
    }
    require(bounded.read_limited_bytes(snapshot_path, MAX_JSON) == raw, "snapshot_changed")
    return {"source-snapshot.json": raw, "build-materials.json": encode(material)}


def read_image_archive(path):
    """顺序读取受限镜像 tar，不解压落盘、不跟随链接、不接受未知成员。"""
    retained = {MATERIAL_DIR + "/source-snapshot.json", MATERIAL_DIR + "/build-materials.json"}
    expected = set(RUNTIME) | set(LICENSES) | {NOTICE} | retained
    found, content, total = {}, {}, 0
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        before = os.fstat(stream.fileno())
        require(stat.S_ISREG(before.st_mode) and before.st_size <= MAX_TOTAL, "archive_budget")
        with tarfile.open(fileobj=stream, mode="r|") as archive:
            for item in archive:
                name = relative(item.name)
                require(name in expected and name not in found and item.isreg()
                        and not item.issym() and not item.islnk() and not item.pax_headers,
                        "invalid_archive_member")
                limit = MAX_JSON if name in retained else MAX_TOTAL
                total += item.size
                require(0 <= item.size <= limit and total <= MAX_TOTAL, "archive_budget")
                source = archive.extractfile(item)
                require(source is not None, "invalid_archive_member")
                hashed, parts, size = hashlib.sha256(), [], 0
                while size < item.size:
                    block = source.read(min(65536, item.size - size))
                    require(block, "archive_short_read")
                    size += len(block)
                    hashed.update(block)
                    if name in retained:
                        parts.append(block)
                found[name] = {"path": name, "bytes": size, "sha256": hashed.hexdigest()}
                if name in retained:
                    content[name.rsplit("/", 1)[1]] = b"".join(parts)
        after = os.fstat(stream.fileno())
        require(all(getattr(before, key) == getattr(after, key)
                    for key in ("st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns")),
                "archive_changed")
    require(set(found) == expected, "missing_archive_member")
    return found, content


def strict_document(raw):
    """内存材料沿用严格 JSON 规则；拒绝重复键和非标准数值。"""
    def unique(pairs):
        """禁止后写覆盖隐藏材料声明。"""
        result = {}
        for key, value in pairs:
            require(key not in result, "duplicate_json_key")
            result[key] = value
        return result

    def constant(_value):
        """JSON 扩展常量不是可接受的材料。"""
        raise MaterialError("invalid_json_constant")

    require(len(raw) <= MAX_JSON, "json_budget")
    result = json.loads(raw, object_pairs_hook=unique, parse_constant=constant)
    require(isinstance(result, dict), "invalid_document")
    return result


def bind(archive_path, snapshot_path, identity_path, fingerprint_path):
    """用镜像实际提取结果核对材料，再产生无自引用的外部绑定回执。"""
    observed, content = read_image_archive(archive_path)
    source_raw = bounded.read_limited_bytes(snapshot_path, MAX_JSON)
    require(content["source-snapshot.json"] == source_raw, "image_snapshot_mismatch")
    source = strict_document(source_raw)
    records = snapshot_records(source)
    material = strict_document(content["build-materials.json"])
    require(set(material) == {"schema", "worker_commit", "source_snapshot_sha256", "duckdb",
                              "httpfs", "build", "outputs", "licenses"}
            and material["schema"] == "xduckdb.build-materials/v1"
            and material["worker_commit"] == source["worker_commit"]
            and material["source_snapshot_sha256"] == sha256(source_raw), "image_material_mismatch")
    require(material["duckdb"] == {
        "commit": source["duckdb_commit"],
        "patch_input_sha256": records[PATCH_INPUT]["sha256"],
        "patch_sha256": records[PATCH]["sha256"],
        "patched_source_sha256": PATCH_OUTPUT_SHA256,
    }, "image_duckdb_mismatch")
    require(material["httpfs"] == {"commit": HTTPFS_COMMIT, "url": HTTPFS_URL,
                                   "gzip_sha256": HTTPFS_GZIP,
                                   "output_sha256": HTTPFS_OUTPUT}, "image_httpfs_mismatch")
    settings = material["build"]
    require(isinstance(settings, dict) and set(settings) == {
        "configuration", "build_testing", "extensions", "duckdb_version", "platform",
        "base_image", "build_jobs", "tools"}, "image_build_settings_mismatch")
    require(settings["configuration"] == "Release" and settings["build_testing"] is False
            and settings["extensions"] == ["parquet"] and settings["duckdb_version"] == "v2.0.0"
            and settings["platform"] == "linux_amd64" and settings["base_image"] == BASE_IMAGE
            and type(settings["build_jobs"]) is int and 1 <= settings["build_jobs"] <= 20,
            "image_build_settings_mismatch")
    tools = settings["tools"]
    require(isinstance(tools, dict) and set(tools) == {"cmake", "cxx"}
            and all(isinstance(value, str)
                    and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9 ._+():/-]{0,127}", value)
                    and value.upper() not in {"UNKNOWN", "NOASSERTION", "NONE"}
                    for value in tools.values()), "image_build_tools_mismatch")
    runtime = [observed[name] for name in sorted(RUNTIME)]
    licenses = [observed[name] for name in sorted(LICENSES)]
    require(encode(material["outputs"]) == encode(runtime)
            and encode(material["licenses"]) == encode(licenses), "image_output_mismatch")
    require(observed["usr/local/lib/httpfs.duckdb_extension"]["sha256"] == HTTPFS_OUTPUT
            and observed["usr/local/lib/httpfs.duckdb_extension"]["bytes"] == HTTPFS_BYTES,
            "image_httpfs_output_mismatch")
    for destination, origin in list(LICENSES.items()) + [(NOTICE, "THIRD_PARTY_NOTICES.md")]:
        require(observed[destination]["sha256"] == records[origin]["sha256"]
                and observed[destination]["bytes"] == records[origin]["bytes"],
                "image_license_mismatch")
    identity = read_json(identity_path)
    image = identity.get("image_id")
    require(isinstance(image, str) and image.startswith("sha256:"), "invalid_image_id")
    hexadecimal(image[7:], 64)
    require(identity.get("worker_source_dirty") is False
            and identity.get("worker_source_commit") == source["worker_commit"], "identity_mismatch")
    fingerprints = bounded.read_limited_bytes(fingerprint_path, 64 * 1024)
    actual = bounded.parse_fingerprints(fingerprints)
    require(actual == {row["path"]: row["sha256"] for row in runtime}, "fingerprint_mismatch")
    content["image-binding.json"] = encode({
        "schema": "xduckdb.image-material-binding/v1", "worker_commit": source["worker_commit"],
        "image_id": image, "materials_sha256": sha256(content["build-materials.json"]),
        "source_snapshot_sha256": sha256(source_raw),
        "runtime_fingerprints_sha256": sha256(fingerprints),
        "runtime_files": runtime, "licenses": licenses,
    })
    return content


def publish(directory, payload, apply):
    """拒绝覆盖产物；dry-run 完成全部输入校验但不创建输出目录。"""
    require(all(relative(name) == name and "/" not in name for name in payload),
            "invalid_output_name")
    require(all(isinstance(raw, bytes) and len(raw) <= MAX_JSON for raw in payload.values()),
            "output_budget")
    require(not directory.is_symlink(), "linked_output_directory")
    require(not directory.exists() or directory.is_dir(), "invalid_output_directory")
    require(all(not os.path.lexists(directory / name) for name in payload), "output_exists")
    if apply:
        directory.mkdir(parents=True, exist_ok=True)
        for name, raw in payload.items():
            fd = os.open(directory / name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644)
            with os.fdopen(fd, "wb") as stream:
                stream.write(raw)


def main():
    """三个命令共用只写目标目录、错误脱敏与计划后执行合同。"""
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    source = commands.add_parser("snapshot", help="从固定提交生成全树快照")
    source.add_argument("--repository", type=Path, required=True)
    source.add_argument("--commit", required=True)
    measured = commands.add_parser("measure", help="读取构建阶段实际输出")
    measured.add_argument("--source-root", type=Path, required=True)
    measured.add_argument("--build-dir", type=Path, required=True)
    measured.add_argument("--snapshot", type=Path, required=True)
    measured.add_argument("--snapshot-sha256", required=True)
    measured.add_argument("--httpfs-gzip", type=Path, required=True)
    measured.add_argument("--httpfs-output", type=Path, required=True)
    measured.add_argument("--build-jobs", type=int, required=True)
    binding = commands.add_parser("bind", help="核对固定镜像导出的材料与实测文件")
    binding.add_argument("--archive", type=Path, required=True)
    binding.add_argument("--snapshot", type=Path, required=True)
    binding.add_argument("--identity", type=Path, required=True)
    binding.add_argument("--fingerprints", type=Path, required=True)
    for command in (source, measured, binding):
        command.add_argument("--output-dir", type=Path, required=True)
        mode = command.add_mutually_exclusive_group(required=True)
        mode.add_argument("--dry-run", action="store_true")
        mode.add_argument("--apply", action="store_true")
    args = parser.parse_args()
    try:
        if args.command == "snapshot":
            require(git_read(args.repository, ["rev-parse", "HEAD"], 64).strip().decode() == args.commit,
                    "head_mismatch")
            require(not git_read(args.repository, ["status", "--porcelain", "--untracked-files=all"],
                                 1024 * 1024), "dirty_source")
            payload = {"source-snapshot.json": encode(snapshot(args.repository, args.commit))}
        elif args.command == "measure":
            payload = measure(args.source_root, args.build_dir, args.snapshot, args.snapshot_sha256,
                              args.httpfs_gzip, args.httpfs_output, args.build_jobs)
        else:
            payload = bind(args.archive, args.snapshot, args.identity, args.fingerprints)
        publish(args.output_dir, payload, args.apply)
        print(json.dumps({"status": "PASS_MATERIAL_CONSISTENCY_ONLY" if args.apply else "PLAN_VALIDATED",
                          "command": args.command, "build_provenance": "NOT_AUTHENTICATED",
                          "outputs": {name: {"bytes": len(raw), "sha256": sha256(raw)}
                                      for name, raw in payload.items()}}, sort_keys=True))
        return 0
    except (MaterialError, bounded.GateError) as error:
        print(json.dumps({"status": "FAIL_BUILD_MATERIALS", "error_category": str(error)}))
        return 1
    except Exception:
        print(json.dumps({"status": "ERROR", "error_category": "unreadable_or_invalid_materials"}))
        return 2


if __name__ == "__main__":
    sys.exit(main())
