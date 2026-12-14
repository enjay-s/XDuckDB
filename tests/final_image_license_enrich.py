#!/usr/bin/env python3
"""用冻结镜像内的来源正文确定性增强 SPDX LicenseRef。"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

if __package__:
    from . import final_image_license_gate as gate
else:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import final_image_license_gate as gate


HASH_REF = re.compile(r"LicenseRef-([0-9a-f]{64})\Z")
LICENSE_REF = re.compile(r"LicenseRef-[A-Za-z0-9.-]+")
COMMON_LICENSE_PATH = re.compile(r"/?(usr/share/common-licenses/[A-Za-z0-9._+-]+)")
MAX_BUNDLE_BYTES = 64 * 1024 * 1024
MAX_TEXT_BYTES = 32 * 1024 * 1024
SHA256 = re.compile(r"[0-9a-f]{64}\Z")

# 仅收录 Debian/Ubuntu 冻结镜像中真实存在的公共许可证文件别名。
# 这里不做法律版本解释；找不到精确正文时宁可失败，也不按名称补写。
COMMON_LICENSE_ALIASES = {
    "GPL-1": "usr/share/common-licenses/GPL-1",
    "GPL-1+": "usr/share/common-licenses/GPL-1",
    "GPL-2": "usr/share/common-licenses/GPL-2",
    "GPL-2+": "usr/share/common-licenses/GPL-2",
    "GPL-3": "usr/share/common-licenses/GPL-3",
    "GPL-3+": "usr/share/common-licenses/GPL-3",
    "LGPL-2": "usr/share/common-licenses/LGPL-2",
    "LGPL-2+": "usr/share/common-licenses/LGPL-2",
    "LGPL-2.1": "usr/share/common-licenses/LGPL-2.1",
    "LGPL-2.1+": "usr/share/common-licenses/LGPL-2.1",
    "LGPL-3": "usr/share/common-licenses/LGPL-3",
    "LGPL-3+": "usr/share/common-licenses/LGPL-3",
    "GFDL-1.2": "usr/share/common-licenses/GFDL-1.2",
    "GFDL-1.2+": "usr/share/common-licenses/GFDL-1.2",
    "GFDL-1.3": "usr/share/common-licenses/GFDL-1.3",
    "GFDL-1.3+": "usr/share/common-licenses/GFDL-1.3",
    "Apache-2.0": "usr/share/common-licenses/Apache-2.0",
    "Artistic": "usr/share/common-licenses/Artistic",
    "BSD-2-clause": "usr/share/common-licenses/BSD",
    "BSD-3-clause": "usr/share/common-licenses/BSD",
    "CC0-1.0": "usr/share/common-licenses/CC0-1.0",
    "MPL-1.1": "usr/share/common-licenses/MPL-1.1",
    "MPL-2.0": "usr/share/common-licenses/MPL-2.0",
}

FAMILY_TOKENS = {
    "GPL": {"gpl"},
    "LGPL": {"lgpl"},
    "GFDL": {"gfdl"},
    "public-domain": {"public", "domain"},
    "PD": {"pd"},
}


def load_json_file(path: Path) -> tuple[dict, str]:
    """读取 JSON，并沿用门禁的有界文件、重复键和常量拒绝规则。"""
    raw = gate.read_report(path)
    value = json.loads(raw, object_pairs_hook=gate.unique_object, parse_constant=gate.reject_constant)
    if not isinstance(value, dict):
        raise gate.GateError("invalid_json_object")
    return value, hashlib.sha256(raw).hexdigest()


def source_index(bundle: dict) -> dict[str, dict]:
    """按来源路径索引已校验正文，并限制总正文预算。"""
    files = bundle.get("files")
    if not isinstance(files, dict) or not files:
        raise gate.GateError("missing_source_files")
    index: dict[str, dict] = {}
    total = 0
    for path, record in files.items():
        if not isinstance(path, str) or not isinstance(record, dict):
            raise gate.GateError("invalid_source_record")
        text = record.get("text")
        digest = record.get("sha256")
        if not isinstance(text, str) or not isinstance(digest, str) or not SHA256.fullmatch(digest):
            raise gate.GateError("invalid_source_text")
        encoded = text.encode("utf-8")
        if hashlib.sha256(encoded).hexdigest() != digest or "\x00" in text:
            raise gate.GateError("source_text_checksum_mismatch")
        total += len(encoded)
        if total > MAX_TEXT_BYTES:
            raise gate.GateError("source_text_budget_exceeded")
        index[path] = {"text": text, "sha256": digest}
    return index


def package_source_paths(bundle: dict) -> dict[str, str]:
    """建立 SPDX 包标识到唯一 Debian copyright 路径的映射。"""
    packages = bundle.get("packages")
    if not isinstance(packages, list):
        raise gate.GateError("missing_bundle_packages")
    result: dict[str, str] = {}
    for package in packages:
        if not isinstance(package, dict):
            raise gate.GateError("invalid_bundle_package")
        spdx_id = package.get("spdx_id")
        path = package.get("copyright_path")
        if not isinstance(spdx_id, str) or not isinstance(path, str) or spdx_id in result:
            raise gate.GateError("invalid_bundle_package_mapping")
        result[spdx_id] = path
    return result


def normalize_label(value: str) -> set[str]:
    """把 Debian/Syft 许可证名称归一为 token 集合，仅用于保守段落匹配。"""
    value = value.lower().replace("+", " ").replace("-", " ").replace("_", " ")
    value = re.sub(r"[^a-z0-9 ]", " ", value)
    return {token for token in value.split() if token}


def dedent_debian_text(lines: list[str]) -> str:
    """还原 DEP-5 续行的一个前导空格，并把占位句点转成空行。"""
    restored = []
    for line in lines:
        if line == ".":
            restored.append("")
        elif line.startswith(" "):
            restored.append(line[1:])
        else:
            restored.append(line)
    return "\n".join(restored).strip("\n")


def parse_license_sections(text: str) -> list[dict]:
    """解析 copyright 中的 License 段及其后随 Comment，不执行文件内容。"""
    sections: list[dict] = []
    current = None
    field = None
    pending_copyright: list[str] = []
    for raw_line in text.splitlines():
        top_level = re.match(r"^([A-Za-z][A-Za-z0-9-]*):(?:\s*(.*))?$", raw_line)
        if top_level and not raw_line.startswith((" ", "\t")):
            name = top_level.group(1)
            value = top_level.group(2) or ""
            if name == "License":
                if current is not None:
                    sections.append(current)
                parts = value.split(None, 1)
                label = parts[0] if parts else ""
                inline = parts[1] if len(parts) > 1 else ""
                current = {
                    "label": label.strip(),
                    "body_lines": [],
                    "comment_lines": [],
                    "copyright_lines": list(pending_copyright),
                }
                pending_copyright = []
                if inline:
                    current["body_lines"].append(inline)
                field = "license"
            elif current is not None and name == "Comment":
                field = "comment"
                if value:
                    current["comment_lines"].append(value)
            elif name == "Copyright":
                field = "copyright"
                if current is not None:
                    if value:
                        current["copyright_lines"].append(value)
                elif value:
                    pending_copyright.append(value)
            elif name == "Files":
                if current is not None:
                    sections.append(current)
                    current = None
                pending_copyright = []
                field = None
            else:
                if current is not None:
                    sections.append(current)
                    current = None
                pending_copyright = []
                field = None
            continue
        if current is None:
            if field == "copyright":
                pending_copyright.append(raw_line)
            continue
        if field == "license":
            current["body_lines"].append(raw_line)
        elif field == "comment":
            current["comment_lines"].append(raw_line)
        elif field == "copyright":
            current["copyright_lines"].append(raw_line)
    if current is not None:
        sections.append(current)
    return sections


def common_license_path(comment: str) -> str | None:
    """从 Comment 中提取精确 common-licenses 路径，不按名称猜测文件。"""
    match = COMMON_LICENSE_PATH.search(comment)
    if not match:
        return None
    return match.group(1)


def matching_sections(raw_name: str, text: str) -> list[dict]:
    """选择与 SPDX 原始许可证名称对应的 DEP-5 段落；匹配不到时返回空列表。"""
    target = normalize_label(raw_name)
    matches = []
    for section in parse_license_sections(text):
        label = normalize_label(section["label"])
        if not target or not label:
            continue
        if target == label:
            matches.append(section)
    return matches


def family_sections(raw_name: str, text: str) -> list[dict]:
    """仅为 Syft 宽标签选择同一许可证族的 DEP-5 段落。"""
    family = license_family(raw_name)
    if family is None:
        return []
    matches = []
    for section in parse_license_sections(text):
        label = normalize_label(section["label"])
        if family.issubset(label):
            matches.append(section)
    return matches


def license_family(raw_name: str) -> set[str] | None:
    """识别 GPL/LGPL/GFDL 等已知许可证族，不推断未知名称的版本等价关系。"""
    target = normalize_label(raw_name)
    for family_name, tokens in FAMILY_TOKENS.items():
        if target == normalize_label(family_name) or target & tokens:
            return tokens
    return None


def source_record(text: str, source_path: str, sources: dict[str, dict], binding: str,
                  block_text: str | None = None) -> dict:
    """构造一条带路径、整文件摘要和正文块摘要的来源映射。"""
    block = text if block_text is None else block_text
    return {
        "text": text,
        "source_path": source_path,
        "source_sha256": sources[source_path]["sha256"],
        "block_sha256": hashlib.sha256(block.encode("utf-8")).hexdigest(),
        "binding": binding,
    }


def section_source(section: dict, copyright_path: str, sources: dict[str, dict]) -> list[dict]:
    """优先解析真正的许可证正文；版权行不冒充许可证正文。"""
    body = dedent_debian_text(section["body_lines"])
    if body.strip():
        return [source_record(body, copyright_path, sources, "dep5-license-section", body)]

    comment = "\n".join(section["comment_lines"])
    common_path = common_license_path(comment)
    if common_path is not None and common_path in sources:
        return [source_record(sources[common_path]["text"], common_path, sources,
                              "deb-common-license")]

    alias_path = COMMON_LICENSE_ALIASES.get(section["label"])
    if alias_path is not None and alias_path in sources:
        return [source_record(sources[alias_path]["text"], alias_path, sources,
                              "deb-common-license-alias")]
    raise gate.GateError("named_license_text_without_source")


def resolve_named_text(
    ref: str,
    raw_name: str,
    copyright_path: str,
    copyright_text: str,
    sources: dict[str, dict],
) -> list[dict]:
    """收集一个包内某个命名引用的确定性来源正文。"""
    sections = matching_sections(raw_name, copyright_text)
    if not sections:
        sections = family_sections(raw_name, copyright_text)
        if sections:
            binding = "dep5-family-aggregate"
        else:
            alias_path = COMMON_LICENSE_ALIASES.get(raw_name)
            if alias_path is not None and alias_path in sources:
                return [source_record(sources[alias_path]["text"], alias_path, sources,
                                     "deb-common-license-alias")]
            if license_family(raw_name) is not None:
                # Syft 名称可能比 Debian copyright 声明更宽或使用不同版本表达。
                # 只对已识别许可证族保留该精确版本包 copyright 全文作为可审计兜底。
                full_text = sources[copyright_path]["text"]
                return [source_record(
                    full_text, copyright_path, sources,
                    "package-copyright-fulltext-fallback", full_text
                )]
            raise gate.GateError("named_license_section_not_found")
    else:
        binding = "dep5-license-section"

    texts: list[dict] = []
    seen = set()
    for section in sections:
        try:
            section_items = section_source(section, copyright_path, sources)
        except gate.GateError:
            continue
        for item in section_items:
            item["binding"] = binding if binding == "dep5-family-aggregate" else item["binding"]
            key = (item["source_path"], item["block_sha256"], item["binding"])
            if key not in seen:
                seen.add(key)
                texts.append(item)
    if not texts:
        alias_path = COMMON_LICENSE_ALIASES.get(raw_name)
        if alias_path is not None and alias_path in sources:
            return [source_record(sources[alias_path]["text"], alias_path, sources,
                                  "deb-common-license-alias")]
    if not texts:
        # DEP-5 允许只声明短标签而把完整许可证放在其他段或公共文件。
        # 若所有精确段都没有独立正文，保留该精确版本 copyright 全文作为可审计来源，
        # 但映射状态明确标记为包级来源兜底，不宣称已完成法律语义归类。
        full_text = sources[copyright_path]["text"]
        return [source_record(
            full_text, copyright_path, sources, "package-copyright-fulltext-fallback", full_text
        )]
    return texts


def new_package_ref(package_id: str, old_ref: str, sources: list[dict]) -> str:
    """由包身份、原引用和来源摘要生成稳定且合法的包级 LicenseRef。"""
    source_key = "|".join(item["source_path"] + ":" + item["block_sha256"] for item in sources)
    digest = hashlib.sha256((package_id + "\0" + old_ref + "\0" + source_key).encode("utf-8")).hexdigest()
    return "LicenseRef-XD-" + digest


def replace_refs(value: object, replacements: dict[str, str]) -> object:
    """递归替换字符串和字符串数组中的旧引用，保留表达式其他部分。"""
    if isinstance(value, str):
        def substitute(match: re.Match) -> str:
            """把正则命中的旧 LicenseRef 替换为包级新引用。"""
            old = match.group(0)
            return replacements.get(old, old)
        return LICENSE_REF.sub(substitute, value)
    if isinstance(value, list):
        return [replace_refs(item, replacements) for item in value]
    if isinstance(value, dict):
        return {key: replace_refs(item, replacements) for key, item in value.items()}
    return value


def file_owner_map(spdx: dict) -> dict[str, str]:
    """从 CONTAINS 关系建立文件到包的唯一归属。"""
    package_ids = {item.get("SPDXID") for item in spdx.get("packages", [])}
    owners: dict[str, str] = {}
    for relationship in spdx.get("relationships", []):
        if relationship.get("relationshipType") != "CONTAINS":
            continue
        package_id = relationship.get("spdxElementId")
        file_id = relationship.get("relatedSpdxElement")
        if package_id not in package_ids:
            continue
        if not isinstance(file_id, str):
            raise gate.GateError("invalid_file_relationship")
        if file_id in owners and owners[file_id] != package_id:
            raise gate.GateError("ambiguous_file_owner")
        owners[file_id] = package_id
    return owners


def enrich(spdx: dict, bundle: dict) -> tuple[dict, dict]:
    """生成增强 SPDX 和映射摘要；映射不代表法律语义裁决。"""
    gate.audit_document(spdx)
    if bundle.get("status") != "SOURCES_COLLECTED_NOT_LICENSE_CLEARED":
        raise gate.GateError("invalid_source_bundle_status")
    root = next((item for item in spdx["packages"] if item.get("primaryPackagePurpose") == "CONTAINER"), None)
    if root is None or bundle.get("worker_source_commit") != root.get("versionInfo"):
        raise gate.GateError("source_bundle_commit_mismatch")
    sources = source_index(bundle)
    copyright_paths = package_source_paths(bundle)
    owners = file_owner_map(spdx)

    records = spdx.get("hasExtractedLicensingInfos")
    if not isinstance(records, list):
        raise gate.GateError("missing_license_records")
    record_ids = {record.get("licenseId") for record in records if isinstance(record, dict)}
    if len(record_ids) != len(records):
        raise gate.GateError("duplicate_license_record")

    enriched = json.loads(json.dumps(spdx))
    new_records: list[dict] = []
    mappings: dict[str, dict] = {}
    cache: dict[tuple[str, str], str] = {}

    def resolve(package_id: str, old_ref: str) -> str:
        """解析包内一个旧引用，并返回稳定的包级增强引用。"""
        cache_key = (package_id, old_ref)
        if cache_key in cache:
            return cache[cache_key]
        if HASH_REF.fullmatch(old_ref):
            cache[cache_key] = old_ref
            return old_ref
        copyright_path = copyright_paths.get(package_id)
        if copyright_path is None or copyright_path not in sources:
            raise gate.GateError("package_copyright_source_missing")
        record = next((item for item in records if item.get("licenseId") == old_ref), None)
        raw_name = old_ref[len("LicenseRef-"):]
        if record is not None and isinstance(record.get("name"), str) and record["name"]:
            raw_name = record["name"]
        texts = resolve_named_text(
            old_ref, raw_name, copyright_path, sources[copyright_path]["text"], sources
        )
        new_id = new_package_ref(package_id, old_ref, texts)
        if new_id not in record_ids:
            combined = "\n\n".join(item["text"] for item in texts).strip()
            new_records.append({
                "licenseId": new_id,
                "name": old_ref,
                "extractedText": combined,
            })
            record_ids.add(new_id)
            mappings[new_id] = {
                "original_license_ref": old_ref,
                "package_spdx_id": package_id,
                "sources": texts,
                "binding": "package-scoped-dep5-mapping",
            }
        cache[cache_key] = new_id
        return new_id

    for package in enriched.get("packages", []):
        package_id = package.get("SPDXID")
        replacements: dict[str, str] = {}
        refs = gate.item_refs(
            package,
            ("licenseDeclared", "licenseConcluded"),
            "licenseInfoFromFiles",
        )
        for old_ref in sorted(refs):
            if old_ref.startswith("LicenseRef-"):
                replacements[old_ref] = resolve(package_id, old_ref)
        for field in ("licenseDeclared", "licenseConcluded"):
            if field in package:
                package[field] = replace_refs(package[field], replacements)
        if "licenseInfoFromFiles" in package:
            package["licenseInfoFromFiles"] = replace_refs(package["licenseInfoFromFiles"], replacements)

    for file_item in enriched.get("files", []):
        file_id = file_item.get("SPDXID")
        package_id = owners.get(file_id)
        replacements = {}
        refs = gate.item_refs(file_item, ("licenseConcluded",), "licenseInfoInFiles")
        for old_ref in sorted(refs):
            if not old_ref.startswith("LicenseRef-"):
                continue
            if package_id is None:
                raise gate.GateError("file_license_without_package_owner")
            replacements[old_ref] = resolve(package_id, old_ref)
        if "licenseConcluded" in file_item:
            file_item["licenseConcluded"] = replace_refs(file_item["licenseConcluded"], replacements)
        if "licenseInfoInFiles" in file_item:
            file_item["licenseInfoInFiles"] = replace_refs(file_item["licenseInfoInFiles"], replacements)

    hash_records = []
    for record in enriched.get("hasExtractedLicensingInfos", []):
        license_id = record.get("licenseId")
        match = HASH_REF.fullmatch(license_id) if isinstance(license_id, str) else None
        if not match:
            continue
        digest = match.group(1)
        package_ids = [pid for pid, path in copyright_paths.items()
                       if sources.get(path, {}).get("sha256") == digest]
        if not package_ids:
            raise gate.GateError("hash_license_without_copyright_source")
        source_path = copyright_paths[package_ids[0]]
        record["extractedText"] = sources[source_path]["text"]
        hash_records.append(record)
        mappings[license_id] = {
            "original_license_ref": license_id,
            "package_spdx_ids": sorted(package_ids),
            "sources": [{
                "text": sources[source_path]["text"],
                "source_path": source_path,
                "source_sha256": digest,
                "block_sha256": digest,
                "binding": "syft-content-hash",
            }],
            "binding": "syft-content-hash",
        }

    enriched["hasExtractedLicensingInfos"] = sorted(
        hash_records + new_records, key=lambda item: item["licenseId"]
    )
    gate.audit_document(enriched)

    summary = {
        "schema": "xduckdb.final-image-license-enrichment/v1",
        "status": "ENRICHED",
        "hash_license_refs": len(hash_records),
        "package_scoped_license_refs": len(new_records),
        "mappings": mappings,
        "legal_acceptance": "NOT_ASSESSED",
        "semantic_license_clearance": "NOT_ASSESSED",
    }
    return enriched, summary


def main(argv: list[str] | None = None) -> int:
    """生成增强 SPDX 和映射摘要；输出路径和正文不进入 stdout。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--spdx", type=Path, required=True)
    parser.add_argument("--sources", type=Path, required=True)
    parser.add_argument("--output-spdx", type=Path, required=True)
    parser.add_argument("--output-mapping", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        spdx, spdx_digest = load_json_file(args.spdx)
        bundle, bundle_digest = load_json_file(args.sources)
        enriched, summary = enrich(spdx, bundle)
        encoded_spdx = (json.dumps(enriched, sort_keys=True, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
        encoded_mapping = (json.dumps(summary, sort_keys=True, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
        if len(encoded_spdx) > MAX_TEXT_BYTES * 2:
            raise gate.GateError("output_too_large")
        with args.output_spdx.open("xb") as output:
            output.write(encoded_spdx)
        with args.output_mapping.open("xb") as output:
            output.write(encoded_mapping)
        result = {
            "status": summary["status"],
            "hash_license_refs": summary["hash_license_refs"],
            "package_scoped_license_refs": summary["package_scoped_license_refs"],
            "input_sha256": {"spdx": spdx_digest, "sources": bundle_digest},
            "output_sha256": {
                "spdx": hashlib.sha256(encoded_spdx).hexdigest(),
                "mapping": hashlib.sha256(encoded_mapping).hexdigest(),
            },
            "legal_acceptance": "NOT_ASSESSED",
        }
        print(json.dumps(result, sort_keys=True, indent=2))
        return 0
    except (OSError, ValueError, RecursionError) as error:
        result = {
            "status": "ERROR",
            "error": str(error) if isinstance(error, gate.GateError) else "invalid_or_unreadable_input",
            "legal_acceptance": "NOT_ASSESSED",
        }
        print(json.dumps(result, sort_keys=True, indent=2))
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
