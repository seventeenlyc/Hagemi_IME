#!/usr/bin/env python3
"""Offline installer asset manifest validator, PE import inspector, and NSIS staging generator.

Pure Python 3 standard library implementation.
Reuses scripts/preview_dependency_audit.py for SYSTEM_DLL_ALLOWLIST, path validation,
and dependency/cycle auditing without modifying it.

SAFETY BOUNDARY:
- Experimental staging & packaging prototype ONLY.
- Performs NO registry writes, NO TSF registration, NO autostart, NO install/uninstall/upgrade.
- Rejects any missing dependency, cross-arch import, path conflict, or license omission.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat
import struct
import sys
from pathlib import Path
from typing import Any

import preview_dependency_audit as pda

IMAGE_FILE_MACHINE_I386 = 0x014C
IMAGE_FILE_MACHINE_AMD64 = 0x8664
PE32_MAGIC = 0x010B
PE32_PLUS_MAGIC = 0x020B
IMAGE_DIRECTORY_ENTRY_IMPORT = 1
IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT = 13


class PeParseError(ValueError):
    """Raised when a PE binary header or import directory is malformed."""


class ManifestInputError(ValueError):
    """Raised when the input staging spec JSON violates the schema."""


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


MAX_PE_BYTES = 256 * 1024 * 1024
MAX_FILE_BYTES = 256 * 1024 * 1024
MAX_PACKAGE_BYTES = 1024 * 1024 * 1024

def _map_rva(rva: int, size: int, sections: list[tuple[int, int, int, int]], file_size: int) -> tuple[int, int]:
    """Map a full range to exactly one declared, file-backed virtual section.

    Raw padding beyond VirtualSize and virtual zero-fill beyond SizeOfRawData
    are not admissible sources for import metadata. This deliberately
    conservative audit is not a Windows loader emulator.
    """
    if not rva or size <= 0 or rva + size > 2**32:
        raise PeParseError("invalid RVA range")
    matches = []
    for va, vs, rp, rs in sections:
        rel = rva - va
        backed = min(vs, rs)
        if 0 <= rel and rel + size <= backed and rp + rs <= file_size:
            matches.append((rp + rel, rp + backed))
    if len(matches) != 1:
        raise PeParseError("RVA range not uniquely mapped to raw section")
    return matches[0]

def _read_c_string(data: bytes, rva: int, sections: list[tuple[int, int, int, int]]) -> str:
    offset, end = _map_rva(rva, 1, sections, len(data))
    stop = data.find(b"\x00", offset, min(end, offset + 260))
    if stop == -1:
        raise PeParseError("unterminated DLL name in section")
    try:
        name = data[offset:stop].decode("ascii")
    except UnicodeDecodeError as exc:
        raise PeParseError("non-ASCII DLL name") from exc
    if not name:
        raise PeParseError("empty DLL name")
    return name.lower()

def _read_bounded(path: Path, limit: int = MAX_FILE_BYTES) -> bytes:
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ManifestInputError("asset exceeds size limit")
    return data

def parse_pe_metadata(path: Path) -> dict[str, Any]:
    """Parse real PE32/PE32+ header, architecture, imports, and delay-imports."""
    return parse_pe_bytes(_read_bounded(path, MAX_PE_BYTES))

def parse_pe_bytes(data: bytes) -> dict[str, Any]:
    file_size = len(data)
    if file_size < 0x40:
        raise PeParseError("file smaller than DOS header")
    if data[:2] != b"MZ":
        raise PeParseError("missing MZ DOS signature")

    (e_lfanew,) = struct.unpack_from("<I", data, 0x3C)
    if e_lfanew < 0x40 or e_lfanew + 24 > file_size:
        raise PeParseError("PE header offset out of bounds")
    if data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        raise PeParseError("missing PE\\0\\0 signature")

    coff_off = e_lfanew + 4
    machine, num_sections, _ts, _sym_ptr, _num_syms, opt_size, _chars = struct.unpack_from(
        "<HHIIIHH", data, coff_off
    )
    if machine == IMAGE_FILE_MACHINE_I386:
        arch = "x86"
    elif machine == IMAGE_FILE_MACHINE_AMD64:
        arch = "x64"
    else:
        raise PeParseError(f"unsupported PE machine type: 0x{machine:04x}")

    opt_off = coff_off + 20
    if opt_off + opt_size > file_size or opt_size < 2:
        raise PeParseError("optional header out of bounds")
    (magic,) = struct.unpack_from("<H", data, opt_off)

    if magic == PE32_MAGIC:
        if arch != "x86":
            raise PeParseError("PE32 magic conflicts with non-x86 machine")
        if opt_size < 96:
            raise PeParseError("PE32 optional header too small")
        (num_rva_and_sizes,) = struct.unpack_from("<I", data, opt_off + 92)
        dd_off = opt_off + 96
    elif magic == PE32_PLUS_MAGIC:
        if arch != "x64":
            raise PeParseError("PE32+ magic conflicts with non-x64 machine")
        if opt_size < 112:
            raise PeParseError("PE32+ optional header too small")
        (num_rva_and_sizes,) = struct.unpack_from("<I", data, opt_off + 108)
        dd_off = opt_off + 112
    else:
        raise PeParseError(f"unsupported optional header magic: 0x{magic:04x}")

    if dd_off + num_rva_and_sizes * 8 > opt_off + opt_size:
        raise PeParseError("data directories exceed optional header size")

    def get_dir(index: int) -> tuple[int, int]:
        if index >= num_rva_and_sizes:
            return 0, 0
        rva, size = struct.unpack_from("<II", data, dd_off + index * 8)
        return rva, size

    sec_off = opt_off + opt_size
    if not 1 <= num_sections <= 96 or sec_off + num_sections * 40 > file_size:
        raise PeParseError("section table exceeds file size")

    sections: list[tuple[int, int, int, int]] = []
    for i in range(num_sections):
        entry_off = sec_off + i * 40
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, entry_off + 8)
        if vaddr + max(vsize, raw_size) > 2**32:
            raise PeParseError("section virtual range overflows")
        if raw_size and (raw_ptr < sec_off + num_sections * 40 or raw_ptr + raw_size > file_size):
            raise PeParseError("section raw range overlaps headers or exceeds file")
        sections.append((vaddr, vsize, raw_ptr, raw_size))
    for i, (va, vs, rp, rs) in enumerate(sections):
        for ob, ovs, op, ors in sections[i + 1:]:
            if max(vs, rs) and max(ovs, ors) and max(va, ob) < min(va + max(vs,rs), ob + max(ovs,ors)):
                raise PeParseError("overlapping virtual sections")
            if rs and ors and max(rp, op) < min(rp + rs, op + ors):
                raise PeParseError("overlapping raw sections")

    def names(index: int, width: int) -> list[str]:
        rva, size = get_dir(index)
        if rva == 0 and size == 0:
            return []
        if not rva or size < width or size > width * (pda.MAX_DEPS_PER_ASSET + 1):
            raise PeParseError("invalid import directory size")
        off, _ = _map_rva(rva, size, sections, file_size)
        result = set()
        for cur in range(off, off + size - width + 1, width):
            words = struct.unpack_from("<" + "I" * (width // 4), data, cur)
            if not any(words):
                return sorted(result)
            if index == IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT and words[0] != 1:
                raise PeParseError("unsupported delay import attributes (RVA required)")
            name_rva = words[3] if width == 20 else words[1]
            result.add(_read_c_string(data, name_rva, sections))
        raise PeParseError("import directory lacks null descriptor within declared range")

    imports = names(IMAGE_DIRECTORY_ENTRY_IMPORT, 20)
    delay_imports = names(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT, 32)

    return {
        "arch": arch,
        "delay_imports": sorted(delay_imports),
        "imports": sorted(imports),
        "magic": f"0x{magic:04x}",
        "machine": f"0x{machine:04x}",
    }


def _finding(code: str, asset: str, detail: str) -> dict[str, str]:
    return {"asset": asset, "code": code, "detail": detail}


def _detect_file_dir_conflicts(target_paths: list[str]) -> list[dict[str, str]]:
    """Detect when a file target path is also used as a parent directory prefix."""
    conflicts: list[dict[str, str]] = []
    lower_map = sorted({p.lower(): p for p in target_paths}.items())
    for i, (p_low, p_orig) in enumerate(lower_map):
        prefix = p_low + "/"
        for other_low, other_orig in lower_map[i + 1 :]:
            if other_low.startswith(prefix):
                conflicts.append(
                    _finding(
                        "PATH_TYPE_CONFLICT",
                        p_orig,
                        f"file path conflicts with child path '{other_orig}'",
                    )
                )
    return conflicts


def build_and_verify_manifest(spec: Any, source_root: Path) -> dict[str, Any]:
    """Validate staging spec against real files on disk, PE headers, deps, and licenses."""
    if not isinstance(spec, dict) or set(spec) != {"assets"}:
        raise ManifestInputError("spec root must be a JSON object")
    assets_raw = spec.get("assets")
    if not isinstance(assets_raw, list) or not 1 <= len(assets_raw) <= pda.MAX_ASSETS:
        raise ManifestInputError("spec.assets must be a JSON array")

    findings: list[dict[str, str]] = []
    records: list[dict[str, Any]] = []
    text_sources: set[str] = set()
    audit_assets: list[dict[str, Any]] = []
    seen_targets: dict[str, str] = {}
    seen_sources: dict[str, str] = {}
    valid_targets: list[str] = []

    root_resolved = source_root.absolute()
    _safe_root(root_resolved)
    total_bytes = 0

    for idx, entry in enumerate(assets_raw):
        if not isinstance(entry, dict) or not {"source_path","target_path","arch"} <= set(entry) or set(entry) - {"source_path","target_path","arch","is_third_party","license_id","license_file"}:
            raise ManifestInputError(f"assets[{idx}] must be a JSON object")
        src_rel = entry.get("source_path")
        dst_rel = entry.get("target_path")
        declared_arch = entry.get("arch")
        is_third_party = entry.get("is_third_party", False)
        if type(is_third_party) is not bool or not isinstance(declared_arch, str) or declared_arch not in {"x86","x64","data"}:
            raise ManifestInputError("invalid asset arch or third-party flag")
        license_id = entry.get("license_id", "")
        license_file = entry.get("license_file", "")

        src_ok, src_canon, src_err = _path_check(src_rel)
        if not src_ok:
            findings.append(_finding("INVALID_SOURCE_PATH", str(src_rel), src_err))
            continue

        dst_ok, dst_canon, dst_err = _path_check(dst_rel)
        if not dst_ok:
            findings.append(_finding("INVALID_TARGET_PATH", str(dst_rel), dst_err))
            continue

        if dst_canon in seen_targets:
            findings.append(
                _finding(
                    "DUPLICATE_TARGET_PATH",
                    dst_rel,
                    f"conflicts with '{seen_targets[dst_canon]}'",
                )
            )
            continue
        seen_targets[dst_canon] = dst_rel
        valid_targets.append(dst_rel)

        if src_canon in seen_sources:
            findings.append(
                _finding(
                    "DUPLICATE_SOURCE_PATH",
                    src_rel,
                    f"conflicts with '{seen_sources[src_canon]}'",
                )
            )
            continue
        seen_sources[src_canon] = src_rel

        try:
            src_abs = _owned_file(root_resolved, src_rel)
            data = _read_bounded(src_abs)
        except (OSError, ManifestInputError) as exc:
            findings.append(_finding("INVALID_SOURCE_FILE", src_rel, str(exc)))
            continue
        total_bytes += len(data)
        if total_bytes > MAX_PACKAGE_BYTES:
            raise ManifestInputError("package size limit exceeded")

        if is_third_party:
            if not isinstance(license_id, str) or not license_id.strip():
                findings.append(
                    _finding("MISSING_LICENSE", dst_rel, "third-party asset missing license_id")
                )
            lic_ok, _lic_canon, lic_err = _path_check(license_file)
            if not lic_ok:
                findings.append(
                    _finding("MISSING_LICENSE", dst_rel, f"invalid license_file: {lic_err}")
                )

        size_bytes = len(data)
        sha256_hex = hashlib.sha256(data).hexdigest()
        is_pe = dst_rel.lower().endswith((".dll", ".exe"))

        rec: dict[str, Any] = {
            "arch": declared_arch if isinstance(declared_arch, str) else "data",
            "is_pe": is_pe,
            "is_third_party": is_third_party,
            "license_file": license_file if isinstance(license_file, str) else "",
            "license_id": license_id if isinstance(license_id, str) else "",
            "sha256": sha256_hex,
            "size_bytes": size_bytes,
            "source_path": src_rel,
            "target_path": dst_rel,
        }

        if not is_pe and (declared_arch != "data" or data.startswith(b"MZ")):
            findings.append(_finding("INVALID_ARCH", dst_rel, "non-PE entry must declare data and not contain an MZ executable"))
            continue
        if is_pe:
            if declared_arch not in pda.VALID_ARCHES:
                findings.append(
                    _finding("INVALID_ARCH", dst_rel, f"PE asset must declare arch in {sorted(pda.VALID_ARCHES)}")
                )
                continue
            try:
                pe_info = parse_pe_bytes(data)
            except PeParseError as exc:
                findings.append(_finding("CORRUPT_PE", dst_rel, str(exc)))
                continue

            if pe_info["arch"] != declared_arch:
                findings.append(
                    _finding(
                        "ARCH_MISMATCH",
                        dst_rel,
                        f"declared '{declared_arch}' but actual PE header is '{pe_info['arch']}'",
                    )
                )
                continue

            rec["delay_imports"] = pe_info["delay_imports"]
            rec["imports"] = pe_info["imports"]
            rec["pe_magic"] = pe_info["magic"]
            rec["pe_machine"] = pe_info["machine"]

            audit_assets.append(
                {
                    "arch": pe_info["arch"],
                    "delay_imports": pe_info["delay_imports"],
                    "imports": pe_info["imports"],
                    "path": dst_rel,
                }
            )

        if not is_pe:
            try:
                decoded = data.decode("utf-8-sig")
                if decoded.strip() and all(c.isprintable() or c in "\r\n\t" for c in decoded):
                    text_sources.add(src_rel)
            except UnicodeError:
                pass
        records.append(rec)

    findings.extend(_detect_file_dir_conflicts(valid_targets))

    for rec in records:
        if rec["is_third_party"] and (rec["license_file"] == rec["source_path"] or rec["license_file"] not in text_sources):
            findings.append(_finding("MISSING_LICENSE", rec["target_path"], "license file must be a distinct, explicitly packaged, nonempty UTF-8 text asset"))
    if not audit_assets:
        findings.append(_finding("NO_PE_ASSETS", "", "at least one valid PE asset required"))
    else:
        try:
            dep_report = pda.audit_manifest({"assets": audit_assets})
        except pda.ManifestSchemaError as exc:
            findings.append(_finding("INVALID_DEPENDENCIES", "", str(exc)))
        else:
            for df in dep_report["findings"]:
                findings.append(_finding(df["code"], df["asset"], f"({df['arch']}) {df['detail']}"))

    findings.sort(key=lambda f: (f["code"], f["asset"], f["detail"]))
    records.sort(key=lambda r: r["target_path"].lower())

    return {
        "asset_count": len(records),
        "finding_count": len(findings),
        "findings": findings,
        "records": records,
        "status": "pass" if not findings else "fail",
        "system_dll_allowlist_count": len(pda.SYSTEM_DLL_ALLOWLIST),
    }


def _path_check(value: Any) -> tuple[bool, str, str]:
    ok, canonical, reason = pda.validate_asset_path(value)
    if ok and "$" in value:
        return False, "", "NSIS variable syntax forbidden in literal asset paths"
    return ok, canonical, reason

def _safe_root(root: Path) -> None:
    if ".." in root.parts:
        raise ManifestInputError("root traversal forbidden")
    # Reject links/junctions in the actual path, including ancestors.
    for part in [*reversed(root.parents), root]:
        st = part.lstat()
        if stat.S_ISLNK(st.st_mode) or getattr(st, "st_file_attributes", 0) & 0x400:
            raise ManifestInputError("reparse point or symlink forbidden")
        if not stat.S_ISDIR(st.st_mode):
            raise ManifestInputError("root component is not a directory")

def _owned_file(root: Path, rel: str) -> Path:
    if not _path_check(rel)[0]:
        raise ManifestInputError("invalid file path")
    p = root / rel
    _safe_root(p.parent)
    st = p.lstat()
    if not stat.S_ISREG(st.st_mode) or getattr(st, "st_file_attributes", 0) & 0x400:
        raise ManifestInputError("asset must be a regular non-reparse file")
    return p

def render_experimental_nsis(manifest: dict[str, Any], out_exe_name: str = "HagemiIME-experimental-setup.exe") -> str:
    """Render a deterministic, NON-TRANSACTIONAL experimental NSIS script.

    Contains ZERO registry writes, ZERO TSF registration, ZERO autostart,
    and ZERO install/uninstall/upgrade operations.
    """
    if manifest.get("status") != "pass" or out_exe_name != "HagemiIME-experimental-setup.exe":
        raise ManifestInputError("invalid NSIS output request")
    lines = [
        "; Hagemi_IME Experimental Staging/Packaging Script (GENERATED - DO NOT EDIT)",
        "; SAFETY NOTICE: Prototype ONLY. No registry writes, no TSF registration,",
        "; no autostart, no real install/uninstall/upgrade transactions.",
        "Unicode true",
        f'Name "HagemiIME Experimental Staging"',
        f'OutFile "{out_exe_name}"',
        "RequestExecutionLevel user",
        "SetCompress off",
        "SetOverwrite off",
        'InstallDir "$EXEDIR\\staging_output_experimental"',
        "",
        'Section "ExperimentalStagingPayload"',
    ]

    for rec in manifest["records"]:
        if not _path_check(rec["target_path"])[0]:
            raise ManifestInputError("invalid NSIS asset path")
        target_win = rec["target_path"].replace("/", "\\")
        parent = "\\".join(target_win.split("\\")[:-1])
        if parent:
            lines.append(f'  SetOutPath "$INSTDIR\\{parent}"')
        else:
            lines.append('  SetOutPath "$INSTDIR"')
        lines.append(f'  File "payload\\{target_win}"')

    lines.extend(
        [
            "SectionEnd",
            "",
        ]
    )
    return "\n".join(lines)


def stage_package(
    manifest: dict[str, Any],
    source_root: Path,
    staging_dir: Path,
) -> Path:
    """Copy verified assets into an isolated staging directory and write manifest + .nsi."""
    if manifest["status"] != "pass":
        raise ManifestInputError("refusing to stage: manifest audit did not pass")

    source_root = source_root.absolute()
    staging_dir = staging_dir.absolute()
    _safe_root(source_root)
    _safe_root(staging_dir.parent)
    if staging_dir == source_root or source_root in staging_dir.parents or staging_dir in source_root.parents:
        raise ManifestInputError("source and staging roots must be separate")
    # Never erase caller-owned contents, including an empty existing directory.
    staging_dir.mkdir(exist_ok=False)
    payload_dir = staging_dir / "payload"
    payload_dir.mkdir()
    for rec in manifest["records"]:
        if not _path_check(rec["target_path"])[0]:
            raise ManifestInputError("invalid target path")
        data = _read_bounded(_owned_file(source_root, rec["source_path"]))
        if len(data) != rec["size_bytes"] or hashlib.sha256(data).hexdigest() != rec["sha256"]:
            raise ManifestInputError("asset changed after verification")
        dst = payload_dir / rec["target_path"]
        dst.parent.mkdir(parents=True, exist_ok=True)
        with dst.open("xb") as out:
            out.write(data)
    # A failed staging retains only its owned scratch files for inspection.
    # The completion marker is written last and compilation requires it.
    with (staging_dir / "manifest.json").open("x", encoding="utf-8", newline="\n") as out:
        out.write(json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True) + "\n")
    nsi_path = staging_dir / "hagemi_ime_experimental.nsi"
    with nsi_path.open("x", encoding="utf-8", newline="\n") as out:
        out.write(render_experimental_nsis(manifest))
    return nsi_path


def _unique_pairs(pairs):
    result = {}
    for key, val in pairs:
        if key in result:
            raise ManifestInputError("duplicate JSON key")
        result[key] = val
    return result

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Validate installer asset manifest with real PE header parsing and generate experimental NSIS staging."
    )
    parser.add_argument("spec", type=Path, help="Input staging spec JSON")
    parser.add_argument("--source-root", type=Path, required=True, help="Root directory containing asset files")
    parser.add_argument("--stage-dir", type=Path, default=None, help="Optional isolated output directory for staged payload + .nsi")
    args = parser.parse_args(argv)

    try:
        spec_obj = json.loads(_read_bounded(args.spec, pda.MAX_INPUT_BYTES).decode("utf-8"), object_pairs_hook=_unique_pairs, parse_constant=lambda _: (_ for _ in ()).throw(ManifestInputError("invalid numeric constant")))
        manifest = build_and_verify_manifest(spec_obj, args.source_root)
    except (OSError, UnicodeDecodeError, json.JSONDecodeError, ManifestInputError) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 2

    sys.stdout.write(json.dumps(manifest, ensure_ascii=False, indent=2, sort_keys=True) + "\n")
    if manifest["status"] != "pass":
        return 1

    if args.stage_dir is not None:
        try:
            stage_package(manifest, args.source_root, args.stage_dir)
        except (OSError, ManifestInputError) as exc:
            sys.stderr.write(f"error: {exc}\n")
            return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())