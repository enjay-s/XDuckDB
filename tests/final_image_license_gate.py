#!/usr/bin/env python3
"""阻断 SPDX 2.3 自定义许可证的缺正文、占位值与悬空引用。

只验证扫描报告内容完整性，不作许可证批准、表达式法律解释或包覆盖率保证。
输入、数组和表达式均有界；诊断仅输出计数与输入摘要，不输出许可证正文或本机路径。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import stat
from collections import Counter
from pathlib import Path


MAX_REPORT_BYTES = 32 * 1024 * 1024
MAX_PACKAGES = 20000
MAX_ITEMS = 100000
MAX_EXPRESSION_BYTES = 16384
TOKEN = re.compile(r"[A-Za-z0-9][A-Za-z0-9.+-]*|[()]")
LICENSE_REF = re.compile(r"LicenseRef-[A-Za-z0-9.-]+")
ELEMENT_ID = re.compile(r"SPDXRef-[A-Za-z0-9.-]+")
PLACEHOLDERS = {"", "NONE", "NOASSERTION"}
ZERO_SHA1_DIGEST = "0" * 40
SOURCE_SHA256 = re.compile(r"[0-9a-f]{64}\Z")
VERSION_ALIAS_TARGETS = {
    "usr/share/common-licenses/GPL": "usr/share/common-licenses/GPL-3",
    "usr/share/common-licenses/LGPL": "usr/share/common-licenses/LGPL-3",
    "usr/share/common-licenses/GFDL": "usr/share/common-licenses/GFDL-1.3",
}


class GateError(ValueError):
    """仅携带固定错误类别，避免将不可信输入或路径带入 CI 日志。"""


def array(value: object, limit: int = MAX_ITEMS) -> list:
    """拒绝非列表、超大列表与非对象条目，不允许损坏输入被静默跳过。"""
    if not isinstance(value, list) or len(value) > limit:
        raise GateError("invalid_or_oversize_array")
    if any(not isinstance(item, dict) for item in value):
        raise GateError("invalid_array_entry")
    return value


def identifier(value: object, pattern: re.Pattern) -> str:
    """验证标识符只含合同字符，控制长度并拒绝空值或错误类型。"""
    if not isinstance(value, str) or len(value) > 512 or not pattern.fullmatch(value):
        raise GateError("invalid_identifier")
    return value


def normalize_source_path(value: object, *, strict: bool = True) -> str:
    """归一化 SPDX 与来源 bundle 共用的文件路径。"""
    if not isinstance(value, str):
        raise GateError("invalid_source_path")
    if value.startswith("./"):
        value = value[2:]
    if value.startswith("/"):
        value = value[1:]
    if strict and (not value or len(value) > 1024 or value.startswith("/")):
        raise GateError("invalid_source_path")
    return value


def checksum_values(checksums: object, algorithm: str) -> list[str]:
    """提取指定算法的校验值，并拒绝损坏的 checksum 数组。"""
    if not isinstance(checksums, list) or len(checksums) > MAX_ITEMS:
        raise GateError("invalid_checksum_array")
    values: list[str] = []
    for entry in checksums:
        if not isinstance(entry, dict):
            raise GateError("invalid_checksum_entry")
        if entry.get("algorithm") == algorithm:
            value = entry.get("checksumValue")
            if not isinstance(value, str):
                raise GateError("invalid_checksum_value")
            values.append(value)
    return values


def bind_spdx_source_checksums(spdx: dict, copyright_paths: set[str]) -> dict[str, str]:
    """建立 SPDX 来源路径到唯一 SHA256 的绑定。

    公共许可证别名只接受“唯一全零 SHA1 占位”或“唯一合法 SHA256”两种记录。
    占位别名延后绑定到固定版本目标；同一归一化路径出现多条记录时拒绝歧义。
    """
    if not isinstance(copyright_paths, set) or any(
        not isinstance(path, str) for path in copyright_paths
    ):
        raise GateError("invalid_copyright_paths")

    expected: dict[str, str] = {}
    placeholder_aliases: set[str] = set()
    seen_paths: set[str] = set()
    files = array(spdx.get("files", []))
    for item in files:
        raw_name = item.get("fileName")
        if not isinstance(raw_name, str):
            raise GateError("invalid_spdx_file_path")
        name = normalize_source_path(raw_name, strict=False)
        if name not in copyright_paths and not name.startswith("usr/share/common-licenses/"):
            continue
        name = normalize_source_path(raw_name)
        if name in seen_paths:
            raise GateError("duplicate_source_checksum")
        seen_paths.add(name)

        checksums = item.get("checksums", [])
        if name in VERSION_ALIAS_TARGETS:
            sha1_digests = checksum_values(checksums, "SHA1")
            sha256_digests = checksum_values(checksums, "SHA256")
            if len(checksums) == 1 and sha1_digests == [ZERO_SHA1_DIGEST]:
                placeholder_aliases.add(name)
                continue
            if (len(sha256_digests) == 1
                    and SOURCE_SHA256.fullmatch(sha256_digests[0])):
                expected[name] = sha256_digests[0]
                continue
            raise GateError("invalid_version_alias_checksum")

        digests = checksum_values(checksums, "SHA256")
        if len(digests) != 1 or not SOURCE_SHA256.fullmatch(digests[0]):
            raise GateError("missing_or_ambiguous_source_checksum")
        expected[name] = digests[0]

    for alias, target in VERSION_ALIAS_TARGETS.items():
        if alias in expected or alias not in placeholder_aliases:
            continue
        if target not in expected:
            raise GateError("missing_or_ambiguous_source_checksum")
        expected[alias] = expected[target]

    if not copyright_paths.issubset(expected):
        raise GateError("copyright_source_not_in_spdx")
    return expected


def license_refs(expression: object) -> set[str]:
    """检查有界表达式结构并提取本地引用；不把未知 SPDX 名称自动认定为合法许可证。

外部 DocumentRef 没有随本报告提供正文，当前门禁拒绝而不是跳过。
括号深度有界，使用迭代状态避免递归解析不可信表达式。
"""
    if not isinstance(expression, str) or len(expression) > MAX_EXPRESSION_BYTES:
        raise GateError("invalid_license_expression")
    expression = expression.strip()
    if expression in {"NONE", "NOASSERTION"}:
        return set()
    tokens = []
    end = 0
    for match in TOKEN.finditer(expression):
        if expression[end:match.start()].strip():
            raise GateError("invalid_license_expression")
        tokens.append(match.group())
        end = match.end()
    if not tokens or expression[end:].strip():
        raise GateError("invalid_license_expression")
    refs: set[str] = set()
    depth, need_operand, need_exception = 0, True, False
    can_take_exception = False
    for token in tokens:
        if need_exception:
            if token in {"AND", "OR", "WITH", "(", ")", "NONE", "NOASSERTION"} or token.startswith(
                ("LicenseRef-", "DocumentRef-")
            ):
                raise GateError("invalid_license_expression")
            need_exception, can_take_exception = False, False
        elif need_operand:
            if token == "(":
                depth += 1
                if depth > 32:
                    raise GateError("expression_depth_exceeded")
                continue
            if token in {"AND", "OR", "WITH", ")", "NONE", "NOASSERTION"}:
                raise GateError("invalid_license_expression")
            if token.startswith("DocumentRef-"):
                raise GateError("external_license_ref_unsupported")
            if token.startswith("LicenseRef-"):
                refs.add(identifier(token, LICENSE_REF))
            need_operand, can_take_exception = False, True
        elif token in {"AND", "OR"}:
            need_operand, can_take_exception = True, False
        elif token == "WITH" and can_take_exception:
            need_exception = True
        elif token == ")" and depth:
            depth -= 1
            can_take_exception = False
        else:
            raise GateError("invalid_license_expression")
    if need_operand or need_exception or depth:
        raise GateError("invalid_license_expression")
    return refs


def item_refs(item: dict, fields: tuple[str, ...], list_field: str) -> set[str]:
    """统一提取 package/file 许可字段，数组存在时也必须逐项校验。"""
    refs: set[str] = set()
    for field in fields:
        if field in item:
            refs.update(license_refs(item[field]))
    if list_field in item:
        expressions = item[list_field]
        if not isinstance(expressions, list) or len(expressions) > MAX_ITEMS:
            raise GateError("invalid_license_info_array")
        for expression in expressions:
            refs.update(license_refs(expression))
    return refs


def audit_document(document: object) -> dict:
    """检查单个完整 SPDX 报告，只有被文档描述的唯一容器聚合项可无许可证断言。"""
    if not isinstance(document, dict) or document.get("spdxVersion") != "SPDX-2.3":
        raise GateError("invalid_spdx_document")
    if document.get("SPDXID") != "SPDXRef-DOCUMENT":
        raise GateError("invalid_document_id")
    packages = array(document.get("packages"), MAX_PACKAGES)
    files = array(document.get("files", []))
    records = array(document.get("hasExtractedLicensingInfos", []))
    relationships = array(document.get("relationships"))
    if not packages:
        raise GateError("empty_package_inventory")
    ids = {"SPDXRef-DOCUMENT"}
    for item in packages + files:
        item_id = identifier(item.get("SPDXID"), ELEMENT_ID)
        if item_id in ids:
            raise GateError("duplicate_element_id")
        ids.add(item_id)
    described = set()
    for relationship in relationships:
        if any(not isinstance(relationship.get(key), str) for key in (
            "spdxElementId", "relatedSpdxElement", "relationshipType"
        )):
            raise GateError("invalid_relationship")
        if (relationship["spdxElementId"] == "SPDXRef-DOCUMENT"
                and relationship["relationshipType"] == "DESCRIBES"):
            described.add(relationship["relatedSpdxElement"])
    roots = {item["SPDXID"] for item in packages
             if item.get("primaryPackagePurpose") == "CONTAINER" and item["SPDXID"] in described}
    if len(roots) != 1 or described != roots or len(packages) <= len(roots):
        raise GateError("invalid_container_inventory")
    findings: Counter[str] = Counter()
    custom: dict[str, bool] = {}
    for record in records:
        ref = identifier(record.get("licenseId"), LICENSE_REF)
        if ref in custom:
            raise GateError("duplicate_license_id")
        text = record.get("extractedText")
        if not isinstance(text, str):
            raise GateError("invalid_license_text")
        valid = text.strip().upper() not in PLACEHOLDERS and "\x00" not in text
        custom[ref] = valid
        if not valid:
            findings["missing_license_text"] += 1
    unresolved: set[str] = set()
    affected_packages = 0
    all_refs: set[str] = set()
    for item in packages:
        for field in ("licenseDeclared", "licenseConcluded"):
            if field not in item:
                raise GateError("missing_package_license_field")
        refs = item_refs(item, ("licenseDeclared", "licenseConcluded"), "licenseInfoFromFiles")
        all_refs.update(refs)
        unresolved.update(refs - custom.keys())
        if any(not custom.get(ref, False) for ref in refs):
            affected_packages += 1
        if item["SPDXID"] not in roots and all(
            item[field].strip() in {"NOASSERTION", "NONE"}
            for field in ("licenseDeclared", "licenseConcluded")
        ):
            findings["package_without_license"] += 1
    for item in files:
        refs = item_refs(item, ("licenseConcluded",), "licenseInfoInFiles")
        all_refs.update(refs)
        unresolved.update(refs - custom.keys())
    if unresolved:
        findings["unresolved_license_ref"] = len(unresolved)
    return {
        "schema": "xduckdb.final-image-license-content-gate/v1",
        "gate": "FAIL" if findings else "PASS_LIMITED_SCOPE",
        "packages_checked": len(packages) - len(roots),
        "container_roots": len(roots),
        "files_checked": len(files),
        "custom_licenses": len(custom),
        "referenced_custom_licenses": len(all_refs),
        "packages_with_unavailable_custom_text": affected_packages,
        "findings": dict(sorted(findings.items())),
        "legal_acceptance": "NOT_ASSESSED",
        "package_coverage": "NOT_ASSESSED",
    }


def unique_object(pairs: list[tuple[str, object]]) -> dict:
    """拒绝重复 JSON 键，避免后一个值覆盖原始失败证据。"""
    value = {}
    for key, item in pairs:
        if key in value:
            raise GateError("duplicate_json_key")
        value[key] = item
    return value


def reject_constant(_: str) -> None:
    """拒绝 NaN 与 Infinity，保持输入为标准 JSON。"""
    raise GateError("invalid_json_constant")


def read_report(path: Path) -> bytes:
    """只读常规文件，拒绝符号链接、特殊文件和超限报告，避免无限等待或内存增长。"""
    descriptor = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    with os.fdopen(descriptor, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode):
            raise GateError("not_regular_file")
        if info.st_size > MAX_REPORT_BYTES:
            raise GateError("report_too_large")
        contents = stream.read(MAX_REPORT_BYTES + 1)
    if len(contents) > MAX_REPORT_BYTES:
        raise GateError("report_too_large")
    return contents


def main(argv: list[str] | None = None) -> int:
    """只输出有界结构化摘要；完整性失败返回 1，读取或结构错误返回 2。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path, help="最终镜像的 SPDX 2.3 JSON 报告")
    args = parser.parse_args(argv)
    digest = None
    try:
        raw = read_report(args.report)
        digest = hashlib.sha256(raw).hexdigest()
        document = json.loads(raw, object_pairs_hook=unique_object, parse_constant=reject_constant)
        summary = audit_document(document)
    except (OSError, ValueError, RecursionError) as error:
        summary = {
            "schema": "xduckdb.final-image-license-content-gate/v1",
            "gate": "ERROR",
            "error": str(error) if isinstance(error, GateError) else "invalid_or_unreadable_report",
            "legal_acceptance": "NOT_ASSESSED",
        }
    summary["input_sha256"] = digest
    print(json.dumps(summary, sort_keys=True, indent=2))
    return {"PASS_LIMITED_SCOPE": 0, "FAIL": 1, "ERROR": 2}[summary["gate"]]


if __name__ == "__main__":
    raise SystemExit(main())
