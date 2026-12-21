#!/usr/bin/env python3
"""审计 DuckWorker 文档链接、HTTP 路由与 SVG 合同。

检查器固定以下企业文档不变量：

1. Markdown 中的仓库相对链接必须解析到仓库内真实文件，外部 URL 和页内锚点不在检查范围。
2. ``docs/api.md`` 的路由表必须与 ``src/server/local_worker.cpp`` 注册的 Trino 路由一致。
3. Markdown 反引号中的仓库源码路径必须存在。
4. 仓内 SVG 图必须自包含，具备可访问的 title/description 和足够的主题色，且不能包含活动或远程内容。

路由检查只做合同级文本匹配，不实现完整 C++ 解析器。它围绕共享 ``route`` 变量提取具体路由片段，
确认文档中的每个模板都能在源码中找到对应注册表达式。
"""

from __future__ import annotations

import argparse
import re
import sys
import urllib.parse
from dataclasses import dataclass
from pathlib import Path


DEFAULT_REPO_ROOT = Path(__file__).resolve().parents[1]
DOCS_GLOB = "*.md"


@dataclass(frozen=True)
class RouteContract:
    """保存 HTTP 方法、路径和源码锚点组成的路由合同。"""
    method: str
    path: str
    source_fragment: str


@dataclass(frozen=True)
class PlanSymbolContract:
    """保存计划文档符号、源码定义位置和必须引用它的文档。"""

    symbol: str
    source_path: str
    source_fragment: str
    doc_paths: tuple[str, ...]


@dataclass(frozen=True)
class FunctionSignatureContract:
    """保存完整 Trino functionId、源码锚点和 canonical 签名文档。"""

    function_id: str
    source_path: str
    source_fragment: str


ROUTE_CONTRACTS = (
    RouteContract("GET", "/v1/info", 'server.Get("/v1/info"'),
    RouteContract("GET", "/readyz", 'server.Get("/readyz"'),
    RouteContract("GET", "/v1/memory", 'server.Get("/v1/memory"'),
    RouteContract("GET", "/v1/xduckdb/metrics", 'server.Get("/v1/xduckdb/metrics"'),
    RouteContract("POST", "/v1/task/{taskId}", "server.Post(route"),
    RouteContract("GET", "/v1/task/{taskId}", "server.Get(route,"),
    RouteContract("GET", "/v1/task/{taskId}/status", 'route + "/status"'),
    RouteContract("GET", "/v1/task/{taskId}/exchange-timing", 'route + "/exchange-timing"'),
    RouteContract(
        "GET",
        "/v1/task/{taskId}/results/{buffer}/{token}",
        'route + "/results/:buffer/:token"',
    ),
    RouteContract(
        "GET",
        "/v1/task/{taskId}/results/{buffer}/{token}/acknowledge",
        'route + "/results/:buffer/:token/acknowledge"',
    ),
    RouteContract(
        "DELETE",
        "/v1/task/{taskId}/results/{buffer}",
        'route + "/results/:buffer"',
    ),
    RouteContract("DELETE", "/v1/task/{taskId}", "server.Delete(route,"),
)


FUNCTION_SIGNATURE_CONTRACTS = (
    FunctionSignatureContract(
        "$not(boolean):boolean",
        "src/plan/function/scalar.cpp",
        'id == "$not(boolean):boolean"',
    ),
    FunctionSignatureContract(
        "$like(varchar(x),likepattern):boolean",
        "src/plan/function/scalar.cpp",
        'id == "$like(varchar(x),likepattern):boolean"',
    ),
    FunctionSignatureContract(
        "year(date):bigint",
        "src/plan/function/scalar.cpp",
        'id == "year(date):bigint"',
    ),
    FunctionSignatureContract(
        "substring(varchar(x),bigint,bigint):varchar(x)",
        "src/plan/function/scalar.cpp",
        'id == "substring(varchar(x),bigint,bigint):varchar(x)"',
    ),
    FunctionSignatureContract(
        "least<e:orderable>(e):e",
        "src/plan/function/scalar.cpp",
        'id == std::string(function_name) + "<e:orderable>(e):e"',
    ),
    FunctionSignatureContract(
        "greatest<e:orderable>(e):e",
        "src/plan/function/scalar.cpp",
        'id == std::string(function_name) + "<e:orderable>(e):e"',
    ),
    FunctionSignatureContract(
        "$divide_round_to_scale(decimal(p,s),bigint):decimal(p,s)",
        "src/plan/function/scalar.cpp",
        'id == "$divide_round_to_scale(decimal(p,s),bigint):decimal(p,s)"',
    ),
    FunctionSignatureContract(
        "count():bigint",
        "src/plan/function/aggregate.cpp",
        'id == "count():bigint"',
    ),
    FunctionSignatureContract(
        "count<t>(t):bigint",
        "src/plan/function/aggregate.cpp",
        'id == "count<t>(t):bigint"',
    ),
    FunctionSignatureContract(
        "sum(bigint):bigint",
        "src/plan/function/aggregate.cpp",
        'id == "sum(bigint):bigint"',
    ),
    FunctionSignatureContract(
        "sum(decimal(p,s)):decimal(38,s)",
        "src/plan/function/aggregate.hpp",
        'decimal_sum_id = "sum(decimal(p,s)):decimal(38,s)"',
    ),
    FunctionSignatureContract(
        "avg(decimal(p,s)):decimal(p,s)",
        "src/plan/function/aggregate.hpp",
        'decimal_avg_id = "avg(decimal(p,s)):decimal(p,s)"',
    ),
    FunctionSignatureContract(
        "bool_or(boolean):boolean",
        "src/plan/function/aggregate.cpp",
        'id == "bool_or(boolean):boolean"',
    ),
    FunctionSignatureContract(
        "min<t:orderable>(t):t",
        "src/plan/function/aggregate.cpp",
        'id == std::string(function) + "<t:orderable>(t):t"',
    ),
    FunctionSignatureContract(
        "max<t:orderable>(t):t",
        "src/plan/function/aggregate.cpp",
        'id == std::string(function) + "<t:orderable>(t):t"',
    ),
    FunctionSignatureContract(
        "$operator$equal<t:comparable>(t,t):boolean",
        "src/plan/operator/binary.cpp",
        'equal_id = "$operator$equal<t:comparable>(t,t):boolean"',
    ),
    FunctionSignatureContract(
        "$operator$less_than<t:orderable>(t,t):boolean",
        "src/plan/operator/binary.cpp",
        'less_id = "$operator$less_than<t:orderable>(t,t):boolean"',
    ),
    FunctionSignatureContract(
        "$operator$less_than_or_equal<t:orderable>(t,t):boolean",
        "src/plan/operator/binary.cpp",
        'less_equal_id = "$operator$less_than_or_equal<t:orderable>(t,t):boolean"',
    ),
    FunctionSignatureContract(
        "$operator$subtract(bigint,bigint):bigint",
        "src/plan/operator/binary.cpp",
        'id == "$operator$subtract(bigint,bigint):bigint"',
    ),
    FunctionSignatureContract(
        "$operator$add<r_precision:min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38),r_scale:min(max(a_scale, b_scale), (min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38) - max((a_precision - a_scale), (b_precision - b_scale))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)",
        "src/plan/operator/binary.cpp",
        "function_name == \"$operator$add\" || function_name == \"$operator$subtract\"",
    ),
    FunctionSignatureContract(
        "$operator$subtract<r_precision:min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38),r_scale:min(max(a_scale, b_scale), (min(((max(a_scale, b_scale) + max((a_precision - a_scale), (b_precision - b_scale))) + 1), 38) - max((a_precision - a_scale), (b_precision - b_scale))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)",
        "src/plan/operator/binary.cpp",
        "function_name == \"$operator$add\" || function_name == \"$operator$subtract\"",
    ),
    FunctionSignatureContract(
        "$operator$multiply<r_precision:min((a_precision + b_precision), 38),r_scale:min((a_scale + b_scale), if(((a_precision + b_precision) - (a_scale + b_scale)) > 32, 6, (38 - ((a_precision + b_precision) - (a_scale + b_scale)))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)",
        "src/plan/operator/binary.cpp",
        '$operator$multiply<r_precision:min((a_precision + b_precision), 38)',
    ),
    FunctionSignatureContract(
        "$operator$divide<r_precision:min((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))), 38),r_scale:min(max(6, ((a_scale + b_precision) + 1)), if(((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))) - max(6, ((a_scale + b_precision) + 1))) > 32, 6, (38 - ((((a_precision - a_scale) + b_scale) + max(6, ((a_scale + b_precision) + 1))) - max(6, ((a_scale + b_precision) + 1))))))>(decimal(a_precision,a_scale),decimal(b_precision,b_scale)):decimal(r_precision,r_scale)",
        "src/plan/operator/binary.cpp",
        'function_name == "$operator$divide"',
    ),
    FunctionSignatureContract(
        "row_number():bigint",
        "src/plan/node/window.cpp",
        'string_field(resolved, "functionId") == std::string(function) + "():bigint"',
    ),
    FunctionSignatureContract(
        "rank():bigint",
        "src/plan/node/window.cpp",
        'string_field(resolved, "functionId") == std::string(function) + "():bigint"',
    ),
    FunctionSignatureContract(
        "dense_rank():bigint",
        "src/plan/node/window.cpp",
        'string_field(resolved, "functionId") == std::string(function) + "():bigint"',
    ),
    FunctionSignatureContract(
        "count<t>(t):bigint",
        "src/plan/node/window.cpp",
        'string_field(resolved, "functionId") == "count<t>(t):bigint"',
    ),
)


MARKDOWN_LINK_PATTERN = re.compile(r"\[[^\]]+\]\(([^)]+)\)")
INLINE_CODE_PATTERN = re.compile(r"`([^`\n]+)`")
SVG_ROOT_PATTERN = re.compile(r"<svg\b[^>]*>", re.IGNORECASE)
SVG_COLOR_PATTERN = re.compile(
    r"(?:fill|stroke)\s*=\s*[\"'](#[0-9a-fA-F]{3,8})[\"']",
    re.IGNORECASE,
)
SVG_EXTERNAL_CONTENT_PATTERNS = (
    re.compile(r"<script\b", re.IGNORECASE),
    re.compile(r"\son[a-z]+\s*=", re.IGNORECASE),
    re.compile(r"(?:href|xlink:href)\s*=\s*[\"']https?://", re.IGNORECASE),
    re.compile(r"url\(\s*['\"]?https?://", re.IGNORECASE),
    re.compile(r"@import", re.IGNORECASE),
)
INLINE_PATH_PREFIXES = (
    "src/",
    "tests/",
    "docs/",
    "deploy/",
    ".github/",
)
INLINE_ROOT_FILES = {
    "README.md",
    "CONTRIBUTING.md",
    "SECURITY.md",
    "CODE_OF_CONDUCT.md",
    "THIRD_PARTY_NOTICES.md",
    "CMakeLists.txt",
}
PATH_SUFFIXES = (
    ".cpp",
    ".cc",
    ".cxx",
    ".hpp",
    ".h",
    ".hh",
    ".py",
    ".md",
    ".json",
    ".svg",
    ".yml",
    ".yaml",
    ".sh",
)

PLAN_SYMBOL_CONTRACTS = (
    PlanSymbolContract(
        "decode_iceberg_task_update",
        "src/protocol/task_update.cpp",
        "TaskUpdate decode_iceberg_task_update(",
        ("docs/plan-parsing.md",),
    ),
    PlanSymbolContract(
        "decode_bigint_scan_plan",
        "src/plan/fragment.cpp",
        "BigintScanPlan decode_bigint_scan_plan(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "decode_expression",
        "src/plan/expression/parser.cpp",
        "ScalarExpression decode_expression(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "decode_scalar_call",
        "src/plan/function/scalar.cpp",
        "ScalarExpression decode_scalar_call(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "aggregate_call",
        "src/plan/function/aggregate.cpp",
        "AggregateCall aggregate_call(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "aggregate_output_type",
        "src/plan/function/aggregate.cpp",
        "std::string_view aggregate_output_type(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "bind_binary_operator",
        "src/plan/operator/binary.cpp",
        "ScalarExpression bind_binary_operator(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "scan_column_comparison",
        "src/plan/operator/binary.cpp",
        "std::optional<SymbolComparison> scan_column_comparison(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "scan_type",
        "src/plan/type/mapping.cpp",
        "iceberg::ColumnProjection scan_type(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "block_type",
        "src/plan/type/mapping.cpp",
        "BlockType block_type(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "bind_join",
        "src/plan/node/join.cpp",
        "void bind_join(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
    PlanSymbolContract(
        "bind_window",
        "src/plan/node/window.cpp",
        "std::optional<BigintScanPlan> bind_window(",
        ("docs/plan-parsing.md", "docs/plan-categories.md"),
    ),
)


def markdown_files(repo_root: Path) -> list[Path]:
    """返回链接合同覆盖的 Markdown 入口。"""
    return sorted(
        [
            *repo_root.glob("*.md"),
            *(repo_root / "docs").rglob("*.md"),
        ]
    )


def slugify_heading(heading: str) -> str:
    """按 GitHub 风格生成页内锚点，保留中文并移除常见标点。"""
    text = heading.strip().lower()
    text = re.sub(r"[`*_~\[\](){}>#!？?：:，,。.、；;“”\"'’‘|\\/]", "", text)
    text = re.sub(r"\s+", "-", text)
    return re.sub(r"-+", "-", text).strip("-")


def heading_anchors(markdown: Path) -> set[str]:
    """返回 Markdown 标题对应的锚点集合，包含重复标题的 GitHub 序号。"""
    counts: dict[str, int] = {}
    for line in markdown.read_text(encoding="utf-8").splitlines():
        match = re.match(r"^\s{0,3}#{1,6}\s+(.+?)\s*#*\s*$", line)
        if not match:
            continue
        slug = slugify_heading(match.group(1))
        counts[slug] = counts.get(slug, 0) + 1
    anchors: set[str] = set()
    seen: dict[str, int] = {}
    for slug, count in counts.items():
        for index in range(count):
            if index == 0:
                anchors.add(slug)
            else:
                anchors.add(f"{slug}-{index}")
    return anchors


def audit_relative_links(repo_root: Path = DEFAULT_REPO_ROOT) -> tuple[list[str], int]:
    """审计相对 Markdown 链接，返回缺失目标和检查数量。

    远程 URL、页内锚点和仅含锚点的目标不由文件系统解析；``<...>`` 包裹与
    查询片段会先归一化。该函数只做静态存在性检查，不验证锚点章节。
    """
    failures: list[str] = []
    relative_link_count = 0
    for markdown in markdown_files(repo_root):
        text = markdown.read_text(encoding="utf-8")
        for raw_target in MARKDOWN_LINK_PATTERN.findall(text):
            target = raw_target.strip().split()[0].strip("<>")
            if not target or target.startswith("#"):
                continue
            if re.match(r"^[a-z][a-z0-9+.-]*:", target, flags=re.IGNORECASE):
                continue

            path_part = urllib.parse.unquote(target.partition("#")[0])
            if not path_part:
                continue
            relative_link_count += 1
            repo_root_resolved = repo_root.resolve()
            resolved = (markdown.parent / path_part).resolve()
            try:
                resolved.relative_to(repo_root_resolved)
                inside_repository = True
            except ValueError:
                inside_repository = False
            if not inside_repository:
                failures.append(
                    f"{markdown.relative_to(repo_root)} -> {target} escapes repository"
                )
            elif not resolved.exists():
                failures.append(f"{markdown.relative_to(repo_root)} -> {target}")
    return failures, relative_link_count


def audit_anchor_links(repo_root: Path = DEFAULT_REPO_ROOT) -> tuple[list[str], int]:
    """检查 Markdown 页内和跨文件锚点是否能解析到真实标题。"""
    failures: list[str] = []
    anchor_count = 0
    anchor_cache: dict[Path, set[str]] = {}
    for markdown in markdown_files(repo_root):
        text = markdown.read_text(encoding="utf-8")
        for raw_target in MARKDOWN_LINK_PATTERN.findall(text):
            target = raw_target.strip().split()[0].strip("<>")
            if not target or "#" not in target:
                continue
            path_part, anchor = target.split("#", 1)
            anchor = urllib.parse.unquote(anchor)
            if not anchor:
                continue
            if re.match(r"^[a-z][a-z0-9+.-]*:", target, flags=re.IGNORECASE):
                continue
            anchor_count += 1
            if not path_part:
                resolved = markdown
            else:
                resolved = (markdown.parent / urllib.parse.unquote(path_part)).resolve()
                if not resolved.is_file():
                    continue
            if resolved not in anchor_cache:
                anchor_cache[resolved] = heading_anchors(resolved)
            if anchor not in anchor_cache[resolved]:
                failures.append(f"{markdown.relative_to(repo_root)} -> {target}")
    return failures, anchor_count


def audit_markdown_structure(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    """检查顶层 Markdown 都有 H1，且 docs 索引覆盖每个 docs 页面。"""
    failures: list[str] = []
    for markdown in sorted(repo_root.glob("*.md")):
        has_h1 = any(
            re.match(r"^\s{0,3}#\s+\S", line)
            for line in markdown.read_text(encoding="utf-8").splitlines()
        )
        if not has_h1:
            failures.append(f"{markdown.relative_to(repo_root)} is missing an H1 heading")

    docs_index = repo_root / "docs" / "README.md"
    if not docs_index.is_file():
        failures.append("docs/README.md is missing")
        return failures
    index_text = docs_index.read_text(encoding="utf-8")
    for page in sorted((repo_root / "docs").glob("*.md")):
        if page.name == "README.md":
            continue
        if f"]({page.name})" not in index_text and f"]({page.name}#" not in index_text:
            failures.append(f"docs/README.md does not index docs/{page.name}")
    return failures


def _inline_path_candidates(raw_code: str) -> list[str]:
    """从行内代码中提取仓库路径候选，避免把普通命令参数误判为文件。

    候选必须带有受支持的目录前缀和文件后缀，或命中根目录固定文档白名单。
    行号后缀和 C++ 作用域后缀会在检查前移除。
    """
    candidates: list[str] = []
    for token in raw_code.split():
        candidate = token.strip("()[]{},;:。，；：")
        candidate = re.sub(r"#L?\d+(?:-\d+)?$", "", candidate)
        candidate = candidate.split("::", 1)[0]
        if candidate.startswith(INLINE_PATH_PREFIXES) and candidate.endswith(PATH_SUFFIXES):
            candidates.append(candidate)
        elif candidate in INLINE_ROOT_FILES:
            candidates.append(candidate)
    return candidates


def audit_inline_source_paths(repo_root: Path = DEFAULT_REPO_ROOT) -> tuple[list[str], int]:
    """检查 Markdown 正文行内代码引用的仓库路径是否存在。

    围栏代码块整体跳过，因为其中可能是命令、输出或生成代码。通配符路径先按
    仓库根目录匹配，再按文件名递归查找，以支持 ``src/*.hpp`` 一类合同表达。
    """
    failures: list[str] = []
    path_count = 0
    for markdown in markdown_files(repo_root):
        in_fence = False
        for line_number, line in enumerate(markdown.read_text(encoding="utf-8").splitlines(), start=1):
            stripped = line.strip()
            if stripped.startswith("```"):
                in_fence = not in_fence
                continue
            if in_fence:
                continue

            for raw_code in INLINE_CODE_PATTERN.findall(line):
                for target in _inline_path_candidates(raw_code):
                    path_count += 1
                    path_part = urllib.parse.unquote(target)
                    if "*" in path_part or "?" in path_part:
                        direct_matches = list(repo_root.glob(path_part))
                        if not direct_matches:
                            pattern_name = Path(path_part).name
                            direct_matches = list(repo_root.rglob(pattern_name))
                        if not direct_matches:
                            failures.append(
                                f"{markdown.relative_to(repo_root)}:{line_number} -> {target}"
                            )
                        continue
                    resolved = (repo_root / path_part).resolve()
                    if not resolved.exists():
                        failures.append(
                            f"{markdown.relative_to(repo_root)}:{line_number} -> {target}"
                        )
    return failures, path_count


def route_template_to_doc_path(source_route: str) -> str:
    """把 cpp-httplib 的 ``:param`` 路由语法转换为文档使用的 ``{param}`` 形式。"""
    return re.sub(r":([A-Za-z_]\w*)", r"{\1}", source_route)


def audit_api_routes(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    """对照源码注册表达式和 ``docs/api.md`` 检查固定路由合同。

    这里使用文本锚点而不是完整 C++ AST 解析，目的是防止新增/删除路由时文档
    表漏更新。它不能证明方法、处理函数或运行时状态码完全正确。
    """
    failures: list[str] = []
    source = (repo_root / "src" / "server" / "local_worker.cpp").read_text(encoding="utf-8")
    api_text = (repo_root / "docs" / "api.md").read_text(encoding="utf-8")

    for contract in ROUTE_CONTRACTS:
        if contract.source_fragment not in source:
            failures.append(f"missing source route fragment for {contract.method} {contract.path}: {contract.source_fragment}")
        if contract.path not in api_text:
            failures.append(f"docs/api.md missing route {contract.method} {contract.path}")

    # 本地回放路由是单独且已明确文档化的模式，必须通过同一个 route 选择表达式与 POST 注册保持关联。
    if 'const std::string route = node ? "/v1/task/:task" : "/v1/task/local";' not in source:
        failures.append("missing registration/local route selection")
    if "POST /v1/task/local" not in api_text:
        failures.append("docs/api.md missing local replay POST /v1/task/local")

    return failures


def audit_external_client_contracts(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    """确认节点注册和 Direct Exchange 两个出站 client 的文档锚点仍存在。"""
    failures: list[str] = []
    api_text = (repo_root / "docs" / "api.md").read_text(encoding="utf-8")
    architecture = (repo_root / "docs" / "architecture.md").read_text(encoding="utf-8")
    required = (
        ("POST /v1/announce", api_text),
        ("direct_exchange_client.cpp", api_text),
        ("TrinoNode::announce()", architecture),
        ("exchange::fetch_remote()", architecture),
    )
    for needle, text in required:
        if needle not in text:
            failures.append(f"missing outbound client contract {needle!r}")
    return failures


def audit_http_reason_contracts(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    """确认 503 reason 枚举、指标计数和 API 文档保持一一对应。"""
    failures: list[str] = []
    source_path = repo_root / "src" / "server" / "local_worker.cpp"
    api_path = repo_root / "docs" / "api.md"
    source = source_path.read_text(encoding="utf-8")
    api_text = api_path.read_text(encoding="utf-8")

    names_match = re.search(
        r"static constexpr std::array names_\{(.*?)\};",
        source,
        re.S,
    )
    if names_match is None:
        return ["missing TaskHttpRejections names_ enumeration"]

    names_block = names_match.group(1)
    reasons = re.findall(r'"([a-z_]+)"', names_block)
    if len(reasons) != len(set(reasons)):
        failures.append("duplicate HTTP 503 reason in names_ enumeration")

    for reason in reasons:
        if f"`{reason}`" not in api_text:
            failures.append(f"docs/api.md missing HTTP 503 reason {reason}")

    capacity_names_match = re.search(
        r"static constexpr std::array capacity_names_\{(.*?)\};",
        source,
        re.S,
    )
    if capacity_names_match is None:
        failures.append("missing split capacity rejection reason enumeration")
    else:
        capacity_reasons = re.findall(r'"([a-z_]+)"', capacity_names_match.group(1))
        for reason in capacity_reasons:
            if f"`{reason}`" not in api_text:
                failures.append(f"docs/api.md missing split capacity reason {reason}")

    if 'response.set_header("Retry-After", "1")' not in source:
        failures.append("missing Retry-After header for split queue capacity")
    if "`Retry-After: 1`" not in api_text:
        failures.append("docs/api.md missing split queue Retry-After contract")

    metrics_contract = 'body << R"({"task_http_503":{)'
    if metrics_contract not in source:
        failures.append("missing task_http_503 metrics serialization")
    if "`task_http_503`" not in api_text:
        failures.append("docs/api.md missing task_http_503 metrics contract")
    if 'body << R"(},"task_http_413":{)' not in source:
        failures.append("missing task_http_413 metrics serialization")
    if "`task_http_413`" not in api_text:
        failures.append("docs/api.md missing task_http_413 metrics contract")

    return failures


def audit_wire_type_contracts(repo_root: Path = DEFAULT_REPO_ROOT) -> tuple[list[str], int]:
    """确认源码识别的 Trino JSON ``@type`` 标签都有 canonical 分类归属。"""
    failures: list[str] = []
    source_files = [
        path
        for path in (repo_root / "src").rglob("*")
        if path.suffix in {".cpp", ".hpp", ".h", ".cc"}
    ]
    labels: set[str] = set()
    patterns = (
        re.compile(r'string_field\([^\n]*?"@type"\s*,\s*"([^"]+)"'),
        re.compile(r'"@type"\s*\)\s*(?:==|!=)\s*"([^"]+)"'),
        re.compile(r'"@type"\s*,\s*"([^"]+)"\s*\)'),
    )
    for source_path in source_files:
        source = source_path.read_text(encoding="utf-8")
        for pattern in patterns:
            labels.update(pattern.findall(source))

    category_text = (repo_root / "docs" / "plan-categories.md").read_text(encoding="utf-8")
    parsing_text = (repo_root / "docs" / "plan-parsing.md").read_text(encoding="utf-8")
    api_text = (repo_root / "docs" / "api.md").read_text(encoding="utf-8")
    documented_text = "\n".join((category_text, parsing_text, api_text))

    for label in sorted(labels):
        if label not in documented_text:
            failures.append(f"missing @type classification for {label}")

    return failures, len(labels)


def audit_trino_type_contracts(repo_root: Path = DEFAULT_REPO_ROOT) -> tuple[list[str], int]:
    """确认类型映射中的基础 Trino 类型都在能力矩阵中登记。"""
    failures: list[str] = []
    mapping_path = repo_root / "src" / "plan" / "type" / "mapping.cpp"
    matrix_path = repo_root / "docs" / "capability-matrix.md"
    mapping_text = mapping_path.read_text(encoding="utf-8")
    matrix_text = matrix_path.read_text(encoding="utf-8")

    types = re.findall(r'if \(type == "([a-z]+)"\)', mapping_text)
    documented_types = {
        "bigint": "BIGINT",
        "varchar": "VARCHAR",
        "integer": "INTEGER",
        "date": "DATE",
        "boolean": "BOOLEAN",
        "varbinary": "VARBINARY",
    }
    for wire_type in sorted(set(types)):
        display_type = documented_types.get(wire_type, wire_type.upper())
        if f"`{display_type}`" not in matrix_text and f"`{wire_type}`" not in matrix_text:
            failures.append(f"missing capability matrix classification for Trino type {wire_type}")

    if 'constexpr std::string_view prefix = "decimal(";' not in mapping_text:
        failures.append("missing DECIMAL prefix parsing contract")
    if "`DECIMAL(p,s)`" not in matrix_text:
        failures.append("missing DECIMAL precision/scale capability contract")

    return failures, len(set(types)) + 1


def audit_plan_symbol_contracts(
    repo_root: Path = DEFAULT_REPO_ROOT,
) -> tuple[list[str], int]:
    """确认计划分类文档中的关键符号仍有源码定义和文档引用。

    该审计只核对显式维护的有限合同，不解析完整 C++ 语法。它用于阻止文档中的
    函数名、文件锚点和真实绑定入口漂移；SQL 函数名和同名 DuckDB 内置函数不
    应加入此合同。
    """
    failures: list[str] = []
    checked_count = 0
    source_cache: dict[Path, str] = {}
    doc_cache: dict[Path, str] = {}

    for contract in PLAN_SYMBOL_CONTRACTS:
        source_path = repo_root / contract.source_path
        if not source_path.is_file():
            failures.append(
                f"plan symbol {contract.symbol}: missing source {contract.source_path}"
            )
            continue
        if source_path not in source_cache:
            source_cache[source_path] = source_path.read_text(encoding="utf-8")
        source_text = source_cache[source_path]
        if contract.source_fragment not in source_text:
            failures.append(
                f"plan symbol {contract.symbol}: source definition fragment not found in "
                f"{contract.source_path}: {contract.source_fragment}"
            )

        for doc_path in contract.doc_paths:
            markdown_path = repo_root / doc_path
            if not markdown_path.is_file():
                failures.append(
                    f"plan symbol {contract.symbol}: missing doc {doc_path}"
                )
                continue
            if markdown_path not in doc_cache:
                doc_cache[markdown_path] = markdown_path.read_text(encoding="utf-8")
            doc_text = doc_cache[markdown_path]
            checked_count += 1
            if contract.symbol not in doc_text:
                failures.append(
                    f"plan symbol {contract.symbol}: missing reference in {doc_path}"
                )

    return failures, checked_count


def audit_function_signature_contracts(
    repo_root: Path = DEFAULT_REPO_ROOT,
) -> tuple[list[str], int]:
    """确认完整 functionId 在源码锚点和 canonical 签名文档中同时存在。"""
    failures: list[str] = []
    signature_path = repo_root / "docs" / "function-signatures.md"
    if not signature_path.is_file():
        return ["missing docs/function-signatures.md"], 0
    signature_text = signature_path.read_text(encoding="utf-8")
    source_cache: dict[Path, str] = {}

    for contract in FUNCTION_SIGNATURE_CONTRACTS:
        source_path = repo_root / contract.source_path
        if not source_path.is_file():
            failures.append(
                f"function signature {contract.function_id}: missing source {contract.source_path}"
            )
            continue
        if source_path not in source_cache:
            source_cache[source_path] = source_path.read_text(encoding="utf-8")
        source_text = source_cache[source_path]
        if contract.source_fragment not in source_text:
            failures.append(
                f"function signature {contract.function_id}: source anchor missing in "
                f"{contract.source_path}: {contract.source_fragment}"
            )
        if contract.function_id not in signature_text:
            failures.append(
                f"function signature {contract.function_id}: missing from docs/function-signatures.md"
            )

    return failures, len(FUNCTION_SIGNATURE_CONTRACTS)


def audit_svg_contracts(repo_root: Path = DEFAULT_REPO_ROOT) -> tuple[list[str], int]:
    """检查仓内 SVG 的可访问元数据、主题色和自包含边界。

    该 Gate 不渲染图形，也不做视觉语义验收；它只阻止缺少 viewBox/title/desc
    或包含脚本、事件处理器、远程资源和 CSS import 的 SVG 进入文档。
    """
    failures: list[str] = []
    svg_files = sorted((repo_root / "docs").rglob("*.svg"))

    for svg_path in svg_files:
        relative_path = svg_path.relative_to(repo_root)
        text = svg_path.read_text(encoding="utf-8")
        root_match = SVG_ROOT_PATTERN.search(text)
        if root_match is None:
            failures.append(f"{relative_path}: missing <svg> root")
            continue

        root_tag = root_match.group(0)
        if not re.search(r"viewBox\s*=\s*[\"'][^\"']+[\"']", root_tag):
            failures.append(f"{relative_path}: svg root missing viewBox")
        if "<title" not in text:
            failures.append(f"{relative_path}: missing <title>")
        if "<desc" not in text:
            failures.append(f"{relative_path}: missing <desc>")

        colors = {color.lower() for color in SVG_COLOR_PATTERN.findall(text)}
        if len(colors) < 5:
            failures.append(
                f"{relative_path}: expected at least 5 theme colors, found {len(colors)}"
            )

        for pattern in SVG_EXTERNAL_CONTENT_PATTERNS:
            if pattern.search(text):
                failures.append(f"{relative_path}: contains active or external SVG content {pattern.pattern}")

    return failures, len(svg_files)


def main(argv: list[str] | None = None) -> int:
    """运行全部文档合同检查并输出有界摘要；任何失败都返回退出码 1。"""
    parser = argparse.ArgumentParser(description="审计 DuckWorker 文档、路由和 SVG 合同")
    parser.add_argument("--src-root", type=Path, default=DEFAULT_REPO_ROOT, help="repository root for ad-hoc checks")
    args = parser.parse_args(argv)

    repo_root = args.src_root.resolve()
    link_failures, relative_link_count = audit_relative_links(repo_root)
    anchor_failures, anchor_count = audit_anchor_links(repo_root)
    structure_failures = audit_markdown_structure(repo_root)
    inline_path_failures, inline_path_count = audit_inline_source_paths(repo_root)
    plan_symbol_failures, plan_symbol_count = audit_plan_symbol_contracts(repo_root)
    wire_type_failures, wire_type_count = audit_wire_type_contracts(repo_root)
    type_failures, type_count = audit_trino_type_contracts(repo_root)
    function_failures, function_signature_count = audit_function_signature_contracts(repo_root)
    svg_failures, svg_count = audit_svg_contracts(repo_root)
    failures = (
        link_failures
        + anchor_failures
        + structure_failures
        + inline_path_failures
        + audit_api_routes(repo_root)
        + audit_external_client_contracts(repo_root)
        + audit_http_reason_contracts(repo_root)
        + plan_symbol_failures
        + wire_type_failures
        + type_failures
        + function_failures
        + svg_failures
    )
    if failures:
        print("docs contract audit FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1

    link_count = sum(
        len(MARKDOWN_LINK_PATTERN.findall(path.read_text(encoding="utf-8")))
        for path in markdown_files(repo_root)
    )
    print(
        "docs contract audit PASS:",
        f"markdown={len(markdown_files(repo_root))}",
        f"markdown_links={link_count}",
        f"relative_links={relative_link_count}",
        f"anchor_links={anchor_count}",
        f"inline_source_paths={inline_path_count}",
        f"plan_symbol_contracts={plan_symbol_count}",
        f"wire_type_labels={wire_type_count}",
        f"trino_types={type_count}",
        f"function_signatures={function_signature_count}",
        f"routes={len(ROUTE_CONTRACTS)}",
        f"svg={svg_count}",
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
