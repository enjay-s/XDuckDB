#!/usr/bin/env python3
"""从冻结镜像的只读 tar 归集 SPDX 已记录的 Debian 许可证源文件。

先以 --dry-run 校验同组参数，再用 --apply 独占创建 JSON。只读原始 SPDX，
不解包、不联网、不执行归档内容，也不把来源归集等同于许可证映射或法律接受。
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import re
import stat
import sys
import tarfile
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

if __package__:
    from . import final_image_license_gate as gate
else:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import final_image_license_gate as gate


MAX_ARCHIVE_BYTES = 256 * 1024 * 1024
MAX_MEMBER_BYTES = 8 * 1024 * 1024
MAX_TOTAL_TEXT_BYTES = 32 * 1024 * 1024
MAX_MEMBERS = 20000
SHA256 = re.compile(r"[0-9a-f]{64}")
ZERO_SHA1 = "0" * 40
COMMIT = re.compile(r"[0-9a-f]{40}")
PACKAGE = re.compile(r"[a-z0-9][a-z0-9+.-]+")
COPYRIGHT = re.compile(r"/usr/share/doc/[a-zA-Z0-9+._:-]+/copyright")
STATUS_PATH = "var/lib/dpkg/status"
VERSION_ALIASES = {
    "usr/share/common-licenses/GPL": "usr/share/common-licenses/GPL-3",
    "usr/share/common-licenses/LGPL": "usr/share/common-licenses/LGPL-3",
    "usr/share/common-licenses/GFDL": "usr/share/common-licenses/GFDL-1.3",
}


def load_json(path: Path) -> tuple[dict, str]:
    """沿用门禁的有界常规文件读取与重复键拒绝，返回原始字节摘要。"""
    raw = gate.read_report(path)
    value = json.loads(raw, object_pairs_hook=gate.unique_object, parse_constant=gate.reject_constant)
    if not isinstance(value, dict):
        raise gate.GateError("invalid_json_object")
    return value, hashlib.sha256(raw).hexdigest()


def safe_path(value: str) -> str:
    """只接受非绝对规范路径；绝不提取归档，因此也不解析链接到宿主机。"""
    if (not isinstance(value, str) or len(value) > 1024 or value.startswith("/")
            or any(part in {"", ".", ".."} for part in value.split("/"))
            or "\\" in value or any(ord(char) < 32 for char in value)):
        raise gate.GateError("unsafe_archive_path")
    return value


def inventory(spdx: dict, identity: dict) -> tuple[list[dict], dict[str, str]]:
    """绑定容器提交、Debian 包的 purl 和源路径；不重新解释或替换许可证表达式。"""
    gate.audit_document(spdx)  # 缺正文仍允许归集，但结构错误不能继续。
    commit = identity.get("worker_source_commit")
    image_id = identity.get("image_id")
    if (not isinstance(commit, str) or not COMMIT.fullmatch(commit)
            or identity.get("worker_source_dirty") is not False
            or not isinstance(image_id, str) or not re.fullmatch(r"sha256:[0-9a-f]{64}", image_id)):
        raise gate.GateError("invalid_image_identity")
    described = {item["relatedSpdxElement"] for item in spdx["relationships"]
                 if item["spdxElementId"] == "SPDXRef-DOCUMENT"
                 and item["relationshipType"] == "DESCRIBES"}
    root = next(item for item in spdx["packages"] if item["SPDXID"] in described)
    if root.get("versionInfo") != commit:
        raise gate.GateError("image_source_commit_mismatch")
    packages = []
    seen = set()
    for item in spdx["packages"]:
        if item is root:
            continue
        refs = gate.array(item.get("externalRefs", []))
        purls = [ref.get("referenceLocator") for ref in refs if ref.get("referenceType") == "purl"]
        if len(purls) != 1 or not isinstance(purls[0], str) or len(purls[0]) > 2048:
            raise gate.GateError("missing_or_ambiguous_package_purl")
        purl = purls[0]
        parsed = urlsplit(purl)
        match = re.fullmatch(r"deb/(?:ubuntu|debian)/([^/@]+)@([^/]+)", parsed.path)
        if parsed.scheme != "pkg" or parsed.netloc or parsed.fragment or not match:
            raise gate.GateError("unsupported_package_type")
        name, version = (unquote(value) for value in match.groups())
        qualifiers = parse_qs(parsed.query, strict_parsing=True)
        arch = qualifiers.get("arch", [])
        if (not PACKAGE.fullmatch(name) or item.get("name") != name
                or item.get("versionInfo") != version or not version or len(version) > 256
                or len(arch) != 1 or not re.fullmatch(r"[a-z0-9-]+", arch[0])
                or (name, arch[0]) in seen):
            raise gate.GateError("invalid_or_duplicate_package_identity")
        seen.add((name, arch[0]))
        source_info = item.get("sourceInfo", "")
        if not isinstance(source_info, str) or len(source_info) > 65536:
            raise gate.GateError("invalid_source_info")
        prefix = "acquired package info from DPKG DB: "
        if source_info.startswith(prefix):
            locations = source_info[len(prefix):].split(", ")
        else:
            locations = []
        copyright_paths = [path[1:] for path in locations if COPYRIGHT.fullmatch(path)]
        if len(copyright_paths) != 1 or "/var/lib/dpkg/status" not in locations:
            raise gate.GateError("missing_or_ambiguous_copyright_source")
        packages.append({
            "spdx_id": item["SPDXID"], "name": name, "version": version,
            "architecture": arch[0], "purl": purl, "copyright_path": copyright_paths[0],
            "license_refs": sorted(gate.item_refs(
                item, ("licenseDeclared", "licenseConcluded"), "licenseInfoFromFiles")),
        })
    copyright_paths = {item["copyright_path"] for item in packages}
    expected: dict[str, str] = {}
    placeholder_aliases: set[str] = set()
    seen_paths: set[str] = set()
    for item in spdx.get("files", []):
        name = item.get("fileName")
        if not isinstance(name, str):
            raise gate.GateError("invalid_spdx_file_path")
        if name.startswith("./"):
            name = name[2:]
        if name.startswith("/"):
            name = name[1:]
        if name not in copyright_paths and not name.startswith("usr/share/common-licenses/"):
            continue
        safe_path(name)
        if name in seen_paths:
            raise gate.GateError("missing_or_ambiguous_source_checksum")
        seen_paths.add(name)
        checksums = gate.array(item.get("checksums", []))
        if name in VERSION_ALIASES and len(checksums) == 1:
            sha1_digests = [entry.get("checksumValue") for entry in checksums
                            if entry.get("algorithm") == "SHA1"]
            if len(sha1_digests) == 1 and sha1_digests[0] == ZERO_SHA1:
                placeholder_aliases.add(name)
                continue
        digests = [entry.get("checksumValue") for entry in checksums
                   if entry.get("algorithm") == "SHA256"]
        if (len(digests) != 1 or not isinstance(digests[0], str) or not SHA256.fullmatch(digests[0])
                or name in expected):
            raise gate.GateError("missing_or_ambiguous_source_checksum")
        expected[name] = digests[0]

    # Ubuntu 的无版本公共许可证名是指向具体版本文件的符号链接。workflow 使用
    # --dereference 归档，因此 tar 中是目标文件正文；目标文件必须先有合法 SHA256，
    # 别名再继承同一摘要，read_archive 会对别名和目标正文分别做强校验。
    for alias, target in VERSION_ALIASES.items():
        if alias in expected or alias not in placeholder_aliases:
            continue
        if target not in expected:
            raise gate.GateError("missing_or_ambiguous_source_checksum")
        expected[alias] = expected[target]

    if not copyright_paths.issubset(expected):
        raise gate.GateError("copyright_source_not_in_spdx")
    return packages, expected


def validate_text(data: bytes) -> str:
    """严格保留 UTF-8 原文，拒绝占位值、空正文及 NUL；不进行法律语义猜测。"""
    text = data.decode("utf-8")
    if text.strip().upper() in gate.PLACEHOLDERS or "\x00" in text:
        raise gate.GateError("missing_source_text")
    return text


def read_archive(path: Path, expected: dict[str, str]) -> tuple[dict, bytes, str]:
    """顺序读有界未压缩 tar，拒绝链接/重复/穿越；只保留合同内源文件，不落地解包。"""
    descriptor = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    with os.fdopen(descriptor, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_size > MAX_ARCHIVE_BYTES:
            raise gate.GateError("invalid_or_oversize_archive")
        raw = stream.read(MAX_ARCHIVE_BYTES + 1)
    if len(raw) > MAX_ARCHIVE_BYTES:
        raise gate.GateError("archive_too_large")
    files, seen, status_bytes = {}, set(), None
    total_bytes = 0
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as archive:
        for index, member in enumerate(archive):
            if index >= MAX_MEMBERS:
                raise gate.GateError("too_many_archive_members")
            name = safe_path(member.name.rstrip("/") if member.isdir() else member.name)
            if name in seen:
                raise gate.GateError("duplicate_archive_path")
            seen.add(name)
            if member.isdir():
                continue
            if not member.isfile() or member.issparse() or member.size < 0:
                raise gate.GateError("unsupported_archive_member")
            if member.size > MAX_MEMBER_BYTES:
                raise gate.GateError("archive_member_too_large")
            if not (name.startswith("usr/share/doc/") or name.startswith("usr/share/common-licenses/")
                    or name == STATUS_PATH):
                raise gate.GateError("unexpected_archive_member")
            if name not in expected and name != STATUS_PATH:
                continue
            total_bytes += member.size
            if total_bytes > MAX_TOTAL_TEXT_BYTES:
                raise gate.GateError("source_text_budget_exceeded")
            handle = archive.extractfile(member)
            if handle is None:
                raise gate.GateError("unreadable_archive_member")
            with handle:
                data = handle.read(MAX_MEMBER_BYTES + 1)
            if len(data) != member.size:
                raise gate.GateError("truncated_archive_member")
            if name == STATUS_PATH:
                status_bytes = data
                continue
            digest = hashlib.sha256(data).hexdigest()
            if digest != expected[name]:
                raise gate.GateError("source_checksum_mismatch")
            files[name] = {"sha256": digest, "bytes": len(data), "text": validate_text(data)}
    if set(files) != set(expected) or status_bytes is None:
        raise gate.GateError("missing_archive_source")
    return files, status_bytes, hashlib.sha256(raw).hexdigest()


def installed_packages(data: bytes) -> dict[tuple[str, str], str]:
    """仅接受唯一的已安装 name/architecture/version，严格拒绝重复 stanza 或字段。"""
    packages = {}
    for stanza in re.split(r"\n\s*\n", data.decode("utf-8").strip()):
        fields = {}
        for line in stanza.splitlines():
            if line.startswith((" ", "\t")):
                continue
            key, separator, value = line.partition(":")
            if not separator or not key or key in fields:
                raise gate.GateError("invalid_dpkg_status")
            fields[key] = value.strip()
        if fields.get("Status") != "install ok installed":
            continue
        name, arch, version = (fields.get(key) for key in ("Package", "Architecture", "Version"))
        if not name or not arch or not version or (name, arch) in packages:
            raise gate.GateError("invalid_or_duplicate_dpkg_package")
        packages[(name, arch)] = version
    return packages


def collect(spdx_path: Path, identity_path: Path, archive_path: Path) -> dict:
    """构造独立来源证据，显式保留映射和法律接受未评估状态。"""
    spdx, spdx_hash = load_json(spdx_path)
    identity, identity_hash = load_json(identity_path)
    packages, expected = inventory(spdx, identity)
    files, status_bytes, archive_hash = read_archive(archive_path, expected)
    installed = installed_packages(status_bytes)
    requested = {(item["name"], item["architecture"]): item["version"] for item in packages}
    if installed != requested:
        raise gate.GateError("dpkg_inventory_mismatch")
    return {
        "schema": "xduckdb.final-image-license-sources/v1",
        "status": "SOURCES_COLLECTED_NOT_LICENSE_CLEARED",
        "worker_source_commit": identity["worker_source_commit"], "image_id": identity["image_id"],
        "input_sha256": {"spdx": spdx_hash, "identity": identity_hash, "archive": archive_hash,
                         "dpkg_status": hashlib.sha256(status_bytes).hexdigest()},
        "packages": packages, "files": files,
        "license_ref_mapping": "NOT_ASSESSED", "legal_acceptance": "NOT_ASSESSED",
        "package_coverage": "SPDX_DEBIAN_INVENTORY_ONLY",
    }


def main(argv: list[str] | None = None) -> int:
    """计划只校验不写入；执行拒绝覆盖现有输出，stdout 始终只含固定类别和计数。"""
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("spdx", "identity", "archive", "output"):
        parser.add_argument("--" + flag, type=Path, required=True)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--dry-run", action="store_true")
    modes.add_argument("--apply", action="store_true")
    args = parser.parse_args(argv)
    try:
        bundle = collect(args.spdx, args.identity, args.archive)
        encoded = (json.dumps(bundle, sort_keys=True, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
        if len(encoded) > MAX_TOTAL_TEXT_BYTES * 2:
            raise gate.GateError("output_budget_exceeded")
        if args.apply:
            with args.output.open("xb") as output:
                output.write(encoded)
        summary = {
            "status": "PLAN_VALIDATED" if args.dry_run else bundle["status"],
            "packages": len(bundle["packages"]), "files": len(bundle["files"]),
            "output_sha256": hashlib.sha256(encoded).hexdigest(), "input_sha256": bundle["input_sha256"],
            "license_ref_mapping": "NOT_ASSESSED", "legal_acceptance": "NOT_ASSESSED",
        }
    except (OSError, ValueError, tarfile.TarError, RecursionError) as error:
        summary = {"status": "ERROR", "error": str(error) if isinstance(error, gate.GateError)
                   else "invalid_or_unreadable_source", "legal_acceptance": "NOT_ASSESSED"}
    print(json.dumps(summary, sort_keys=True, indent=2))
    return 2 if summary["status"] == "ERROR" else 0


if __name__ == "__main__":
    raise SystemExit(main())
