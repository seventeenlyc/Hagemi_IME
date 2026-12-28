#!/usr/bin/env python3
"""Offline synthetic PE import/delay-import dependency manifest auditor.

Pure Python 3 standard library implementation.
Does NOT parse real PE binaries, access the network, run installers, or touch devices.
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import deque
from pathlib import Path
from typing import Any

# Explicit, auditable Windows system DLL allowlist (lowercase canonical names).
# NO broad wildcards or prefix/regex matches are permitted.
SYSTEM_DLL_ALLOWLIST: frozenset[str] = frozenset(
    {
        "advapi32.dll",
        "bcrypt.dll",
        "comctl32.dll",
        "comdlg32.dll",
        "crypt32.dll",
        "dwmapi.dll",
        "gdi32.dll",
        "imm32.dll",
        "kernel32.dll",
        "kernelbase.dll",
        "msctf.dll",
        "ntdll.dll",
        "ole32.dll",
        "oleaut32.dll",
        "rpcrt4.dll",
        "sechost.dll",
        "shell32.dll",
        "shlwapi.dll",
        "ucrtbase.dll",
        "user32.dll",
        "uxtheme.dll",
        "version.dll",
        "winhttp.dll",
        "ws2_32.dll",
        # Actual x86/x64 hosted preview imports; verify the explicit names
        # on hosted Windows with verify_preview_system_dependencies.ps1.
        "api-ms-win-shcore-scaling-l1-1-1.dll",
        "d2d1.dll",
        "d3d11.dll",
        "dbghelp.dll",
        "dcomp.dll",
        "dwrite.dll",
        "dxgi.dll",
        "msimg32.dll",
        "wininet.dll",
        # Explicit core API-Set contracts used by MSVC / MinGW C++ runtimes.
        "api-ms-win-core-console-l1-1-0.dll",
        "api-ms-win-core-errorhandling-l1-1-0.dll",
        "api-ms-win-core-file-l1-1-0.dll",
        "api-ms-win-core-handle-l1-1-0.dll",
        "api-ms-win-core-heap-l1-1-0.dll",
        "api-ms-win-core-libraryloader-l1-2-0.dll",
        "api-ms-win-core-localization-l1-2-0.dll",
        "api-ms-win-core-memory-l1-1-0.dll",
        "api-ms-win-core-processenvironment-l1-1-0.dll",
        "api-ms-win-core-processthreads-l1-1-0.dll",
        "api-ms-win-core-processthreads-l1-1-1.dll",
        "api-ms-win-core-profile-l1-1-0.dll",
        "api-ms-win-core-rtlsupport-l1-1-0.dll",
        "api-ms-win-core-string-l1-1-0.dll",
        "api-ms-win-core-synch-l1-1-0.dll",
        "api-ms-win-core-synch-l1-2-0.dll",
        "api-ms-win-core-sysinfo-l1-1-0.dll",
        "api-ms-win-core-timezone-l1-1-0.dll",
        "api-ms-win-core-util-l1-1-0.dll",
        "api-ms-win-crt-convert-l1-1-0.dll",
        "api-ms-win-crt-environment-l1-1-0.dll",
        "api-ms-win-crt-filesystem-l1-1-0.dll",
        "api-ms-win-crt-heap-l1-1-0.dll",
        "api-ms-win-crt-locale-l1-1-0.dll",
        "api-ms-win-crt-math-l1-1-0.dll",
        "api-ms-win-crt-runtime-l1-1-0.dll",
        "api-ms-win-crt-stdio-l1-1-0.dll",
        "api-ms-win-crt-string-l1-1-0.dll",
        "api-ms-win-crt-time-l1-1-0.dll",
        "api-ms-win-crt-utility-l1-1-0.dll",
    }
)

# API-set implementation host verified by OS loader; forbidden as payload,
# not an additional unconditional import exemption.
SYSTEM_HOST_NAMES_FORBIDDEN_IN_PAYLOAD: frozenset[str] = frozenset({"shcore.dll"})

VALID_ARCHES: frozenset[str] = frozenset({"x86", "x64"})
INVALID_PATH_CHARS: frozenset[str] = frozenset('<>:"|?*')
MAX_INPUT_BYTES = 4 * 1024 * 1024
MAX_ASSETS = 4096
MAX_DEPS_PER_ASSET = 4096
MAX_TOTAL_DEPS = 100_000
MAX_PATH = 512
RESERVED_NAMES = frozenset({"con", "prn", "aux", "nul", "conin$", "conout$"} |
                           {f"{prefix}{n}" for prefix in ("com", "lpt") for n in range(1, 10)})

def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for key, value in pairs:
        if key in obj:
            raise ManifestSchemaError("duplicate JSON member")
        obj[key] = value
    return obj

def _reject_number(value: str) -> Any:
    # No numeric fields exist in this schema; reject before conversion.
    raise ManifestSchemaError("JSON numbers are forbidden by the manifest schema")

def _valid_segment(seg: str) -> bool:
    return (bool(seg) and seg not in (".", "..") and len(seg) <= 255
            and seg.strip() == seg and not seg.endswith(".")
            and seg.split(".", 1)[0].rstrip(" ").lower() not in RESERVED_NAMES
            and all(32 <= ord(ch) < 127 and ch not in INVALID_PATH_CHARS for ch in seg))


class ManifestSchemaError(ValueError):
    """Raised when the input manifest JSON violates the required schema."""


def _make_finding(code: str, asset: str, arch: str, detail: str) -> dict[str, str]:
    return {
        "arch": arch,
        "asset": asset,
        "code": code,
        "detail": detail,
    }


def validate_asset_path(raw_path: Any) -> tuple[bool, str, str]:
    """Validate a manifest asset path.

    Returns (is_valid, canonical_lower_path, error_reason).
    Requires clean relative POSIX-style paths using '/' separators.
    """
    if not isinstance(raw_path, str):
        return False, "", "path must be a string"
    if len(raw_path) > MAX_PATH:
        return False, "", "path exceeds length limit"
    if not raw_path or raw_path.strip() != raw_path:
        return False, "", "path must be non-empty without leading/trailing whitespace"
    if any(ord(ch) < 32 for ch in raw_path):
        return False, "", "path contains control character"
    if "\\" in raw_path:
        return False, "", "backslash separator is forbidden; use canonical '/'"
    if raw_path.startswith("/") or raw_path.startswith("//"):
        return False, "", "absolute or UNC path is forbidden"
    if len(raw_path) >= 2 and raw_path[0].isalpha() and raw_path[1] == ":":
        return False, "", "Windows drive-letter path is forbidden"
    if any(ch in INVALID_PATH_CHARS for ch in raw_path):
        return False, "", "path contains forbidden character"
    if raw_path.endswith("/"):
        return False, "", "trailing slash is forbidden"
    if "//" in raw_path:
        return False, "", "empty path segment ('//') is forbidden"

    segments = raw_path.split("/")
    for seg in segments:
        if not _valid_segment(seg):
            return False, "", "invalid or reserved path segment"

    return True, raw_path.lower(), ""


def _validate_dll_name(raw_name: Any) -> tuple[bool, str, str]:
    if (not isinstance(raw_name, str) or raw_name.strip() != raw_name
            or "/" in raw_name or "\\" in raw_name or not _valid_segment(raw_name)):
        return False, "", "invalid dependency basename"
    if not raw_name.lower().endswith(".dll") or len(raw_name) <= 4:
        return False, "", "dependency must be an explicit DLL basename"
    return True, raw_name.lower(), ""


def _canonicalize_cycle(cycle_nodes: list[str]) -> tuple[str, ...]:
    min_idx = min(range(len(cycle_nodes)), key=lambda i: cycle_nodes[i])
    return tuple(cycle_nodes[min_idx:] + cycle_nodes[:min_idx])


def _components(nodes: list[str], adjacency: dict[str, list[str]]) -> list[set[str]]:
    """Iterative Kosaraju SCCs; no recursion or elementary-cycle enumeration."""
    reverse: dict[str, list[str]] = {node: [] for node in nodes}
    for src in nodes:
        for dst in adjacency[src]:
            reverse[dst].append(src)
    seen: set[str] = set()
    order: list[str] = []
    for root in nodes:
        if root in seen:
            continue
        seen.add(root)
        stack = [(root, iter(adjacency[root]))]
        while stack:
            node, it = stack[-1]
            nxt = next(it, None)
            if nxt is None:
                order.append(node)
                stack.pop()
            elif nxt not in seen:
                seen.add(nxt)
                stack.append((nxt, iter(adjacency[nxt])))
    seen.clear()
    result: list[set[str]] = []
    for root in reversed(order):
        if root in seen:
            continue
        comp = {root}
        seen.add(root)
        todo = [root]
        while todo:
            for nxt in reverse[todo.pop()]:
                if nxt not in seen:
                    seen.add(nxt)
                    comp.add(nxt)
                    todo.append(nxt)
        result.append(comp)
    return result


def _cycle_through_edge(src: str, dst: str, comp: set[str],
                        adjacency: dict[str, list[str]]) -> tuple[str, ...]:
    if src == dst:
        return (src,)
    parents: dict[str, str | None] = {dst: None}
    queue = deque([dst])
    while queue:
        node = queue.popleft()
        for nxt in adjacency[node]:
            if nxt not in comp or nxt in parents:
                continue
            parents[nxt] = node
            if nxt == src:
                path = [src]
                while path[-1] != dst:
                    path.append(parents[path[-1]])  # type: ignore[arg-type]
                return _canonicalize_cycle([src] + list(reversed(path))[:-1])
            queue.append(nxt)
    raise ManifestSchemaError("internal cycle witness unavailable")


def _find_cycles(nodes: list[str], edges: dict[str, list[tuple[str, str]]],
                 ) -> list[tuple[tuple[str, ...], bool]]:
    """One deterministic witness per SCC for each applicable edge category.

    Ordinary cycles use ordinary edges only; delay cycles contain a delay edge.
    Reporting all elementary cycles would be exponential in dense graphs.
    """
    findings: list[tuple[tuple[str, ...], bool]] = []
    nodes = sorted(nodes)
    for delay in (False, True):
        adj = {src: sorted({dst for dst, kind in edges[src]
                            if delay or kind == "import"}) for src in nodes}
        for comp in _components(nodes, adj):
            if len(comp) == 1:
                src = next(iter(comp))
                if src not in adj[src]:
                    continue
            witness = None
            for src in sorted(comp):
                for dst, kind in sorted(edges[src]):
                    if dst in comp and kind == ("delay_import" if delay else "import"):
                        witness = (src, dst)
                        break
                if witness is not None:
                    break
            if witness is not None:
                findings.append((_cycle_through_edge(*witness, comp, adj), delay))
    return sorted(findings)


def audit_manifest(manifest: Any) -> dict[str, Any]:
    """Audit a parsed synthetic PE import/delay-import manifest dictionary."""
    if not isinstance(manifest, dict):
        raise ManifestSchemaError("manifest root must be a JSON object")
    if set(manifest) != {"assets"}:
        raise ManifestSchemaError("manifest must contain only assets")
    assets_raw = manifest["assets"]
    if not isinstance(assets_raw, list) or not 1 <= len(assets_raw) <= MAX_ASSETS:
        raise ManifestSchemaError("assets must be a nonempty bounded JSON array")
    total_deps = 0
    for entry in assets_raw:
        if not isinstance(entry, dict) or not {"path", "arch"} <= set(entry) or set(entry) - {"path", "arch", "imports", "delay_imports"}:
            raise ManifestSchemaError("invalid asset fields")
        if not isinstance(entry["arch"], str) or entry["arch"] not in VALID_ARCHES:
            raise ManifestSchemaError("invalid architecture")
        if not isinstance(entry["path"], str):
            raise ManifestSchemaError("asset path must be a string")
        for field in ("imports", "delay_imports"):
            values = entry.get(field, [])
            if not isinstance(values, list) or len(values) > MAX_DEPS_PER_ASSET:
                raise ManifestSchemaError("invalid or oversized dependency array")
            if any(not isinstance(value, str) for value in values):
                raise ManifestSchemaError("dependency name must be a string")
            total_deps += len(values)
            if total_deps > MAX_TOTAL_DEPS:
                raise ManifestSchemaError("dependency count limit exceeded")
    # Canonical ordering even for colliding assets, independent of caller order.
    assets_raw = sorted(assets_raw, key=lambda entry: (
        entry["path"].lower(), entry["arch"], entry["path"],
        tuple(sorted(entry.get("imports", []))), tuple(sorted(entry.get("delay_imports", [])))))

    findings: list[dict[str, str]] = []
    seen_paths: dict[str, str] = {}
    seen_arch_basename: dict[tuple[str, str], str] = {}

    # Validated records keyed by (arch, basename_lower)
    assets_by_key: dict[tuple[str, str], dict[str, Any]] = {}
    arches_by_basename: dict[str, set[str]] = {}

    for entry in assets_raw:
        raw_path = entry["path"]
        raw_arch = entry["arch"]
        raw_imports = entry.get("imports", [])
        raw_delay = entry.get("delay_imports", [])

        path_ok, canon_path, path_err = validate_asset_path(raw_path)
        if not path_ok:
            display_path = raw_path if len(raw_path) <= MAX_PATH else (
                raw_path[:MAX_PATH] + f"...(length={len(raw_path)})")
            findings.append(_make_finding("INVALID_PATH", display_path, raw_arch, path_err))
            continue

        if canon_path in seen_paths:
            findings.append(
                _make_finding(
                    "DUPLICATE_ASSET",
                    raw_path,
                    raw_arch,
                    f"duplicate path (case-insensitive) conflicts with '{seen_paths[canon_path]}'",
                )
            )
            continue
        seen_paths[canon_path] = raw_path

        # Canonical sorting puts every file path before its descendants.
        # Inventory paths share the same Windows directory tree across arches.
        parent = canon_path.rpartition("/")[0]
        while parent:
            if parent in seen_paths:
                findings.append(_make_finding(
                    "PATH_TYPE_CONFLICT", raw_path, raw_arch,
                    f"parent directory conflicts with file '{seen_paths[parent]}'",
                ))
                break
            parent = parent.rpartition("/")[0]

        basename_lower = canon_path.rsplit("/", 1)[-1]
        if basename_lower in SYSTEM_DLL_ALLOWLIST or basename_lower in SYSTEM_HOST_NAMES_FORBIDDEN_IN_PAYLOAD:
            findings.append(_make_finding("SYSTEM_NAME_COLLISION", raw_path, raw_arch,
                                          "bundled asset shadows a system allowlist name"))
        key = (raw_arch, basename_lower)
        if key in seen_arch_basename:
            findings.append(
                _make_finding(
                    "DUPLICATE_ASSET",
                    raw_path,
                    raw_arch,
                    f"duplicate {raw_arch} basename '{basename_lower}' conflicts with '{seen_arch_basename[key]}'",
                )
            )
            continue
        seen_arch_basename[key] = raw_path

        valid_imports: list[tuple[str, str]] = []
        for kind, raw_list in (("import", raw_imports), ("delay_import", raw_delay)):
            seen_deps: set[str] = set()
            for dep in raw_list:
                dep_ok, dep_lower, dep_err = _validate_dll_name(dep)
                if not dep_ok:
                    findings.append(
                        _make_finding("INVALID_DEPENDENCY", raw_path, raw_arch, f"{kind}: {dep_err}")
                    )
                    continue
                if dep_lower in seen_deps:
                    findings.append(
                        _make_finding(
                            "DUPLICATE_DEPENDENCY",
                            raw_path,
                            raw_arch,
                            f"duplicate {kind} entry '{dep_lower}'",
                        )
                    )
                    continue
                seen_deps.add(dep_lower)
                valid_imports.append((dep_lower, kind))

        assets_by_key[key] = {
            "path": raw_path,
            "arch": raw_arch,
            "basename": basename_lower,
            "deps": sorted(valid_imports, key=lambda x: (x[1], x[0])),
        }
        arches_by_basename.setdefault(basename_lower, set()).add(raw_arch)

    # Check dependencies: system allowlist, cross-arch, missing.
    graph_nodes: dict[str, list[str]] = {"x86": [], "x64": []}
    graph_edges: dict[str, dict[str, list[tuple[str, str]]]] = {"x86": {}, "x64": {}}

    for key in sorted(assets_by_key.keys()):
        rec = assets_by_key[key]
        arch = rec["arch"]
        src_name = rec["basename"]
        graph_nodes[arch].append(src_name)
        graph_edges[arch][src_name] = []

        for dep_lower, kind in rec["deps"]:
            if dep_lower in SYSTEM_DLL_ALLOWLIST:
                continue
            same_arch_key = (arch, dep_lower)
            if same_arch_key in assets_by_key:
                graph_edges[arch][src_name].append((dep_lower, kind))
                continue
            other_arches = sorted(arches_by_basename.get(dep_lower, set()) - {arch})
            if other_arches:
                findings.append(
                    _make_finding(
                        "CROSS_ARCH_IMPORT",
                        rec["path"],
                        arch,
                        f"{kind} '{dep_lower}' only exists for arch {other_arches}",
                    )
                )
            else:
                findings.append(
                    _make_finding(
                        "MISSING_DEPENDENCY",
                        rec["path"],
                        arch,
                        f"{kind} '{dep_lower}' is not in manifest or system allowlist",
                    )
                )

    # Deterministic cycle detection per architecture.
    for arch in sorted(VALID_ARCHES):
        cycles = _find_cycles(graph_nodes[arch], graph_edges[arch])
        for cyc_nodes, has_delay in cycles:
            code = "DELAY_IMPORT_CYCLE" if has_delay else "IMPORT_CYCLE"
            cycle_str = " -> ".join(list(cyc_nodes) + [cyc_nodes[0]])
            findings.append(
                _make_finding(
                    code,
                    assets_by_key[(arch, cyc_nodes[0])]["path"],
                    arch,
                    f"dependency cycle detected: {cycle_str}",
                )
            )

    findings.sort(key=lambda f: (f["code"], f["arch"], f["asset"], f["detail"]))
    status = "pass" if not findings else "fail"
    return {
        "asset_count": len(assets_by_key),
        "finding_count": len(findings),
        "findings": findings,
        "status": status,
    }


def format_report_text(report: dict[str, Any]) -> str:
    lines = [
        f"status: {report['status']}",
        f"asset_count: {report['asset_count']}",
        f"finding_count: {report['finding_count']}",
    ]
    for f in report["findings"]:
        asset = json.dumps(f["asset"], ensure_ascii=True)
        detail = json.dumps(f["detail"], ensure_ascii=True)
        lines.append(f"[{f['code']}] ({f['arch']}) {asset}: {detail}")
    return "\n".join(lines) + "\n"


def format_report_json(report: dict[str, Any]) -> str:
    return json.dumps(report, ensure_ascii=True, indent=2, sort_keys=True) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Audit synthetic x86/x64 PE import/delay-import dependency manifests."
    )
    parser.add_argument("manifest", type=Path, help="Path to input manifest JSON file")
    parser.add_argument(
        "--format",
        choices=("json", "text"),
        default="json",
        help="Deterministic output format (default: json)",
    )
    args = parser.parse_args(argv)

    try:
        with args.manifest.open("rb") as source:
            raw_bytes = source.read(MAX_INPUT_BYTES + 1)
        if len(raw_bytes) > MAX_INPUT_BYTES:
            raise ManifestSchemaError("manifest byte limit exceeded")
        manifest_obj = json.loads(raw_bytes.decode("utf-8"), object_pairs_hook=_unique_object,
                                  parse_int=_reject_number, parse_float=_reject_number,
                                  parse_constant=_reject_number)
        report = audit_manifest(manifest_obj)
    except (OSError, ValueError, RecursionError) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 2

    # Byte output avoids newline translation on Windows and console codepage effects.
    formatted = format_report_json(report) if args.format == "json" else format_report_text(report)
    sys.stdout.buffer.write(formatted.encode("utf-8"))

    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
