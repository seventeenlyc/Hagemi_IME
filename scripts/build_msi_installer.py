#!/usr/bin/env python3
"""Offline-first Windows Installer (MSI) toolchain lock verifier, payload stager,
WiX v5 project generator, and local-feed builder for Hagemi IME.

Design goals:
- Fail-closed supply-chain verification: pins WiX Toolset 5.0.2 zero-transitive
  NuGet packages by exact byte size, SHA-256, and official NuGet SHA-512.
- Clean flat Program Files layout: %ProgramFiles%\\HagemiIME\\{x64,x86,licenses}
  with no legacy active/ slot wrapper or runtime-ready.v1 deadlock files.
- Pluggable payload support: stages either an existing verified 85/91/92
  generation directory (dropping legacy first_run/*.ps1 and HagemiIME-FirstRun.exe)
  or any flat x64/x86/licenses directory (including future simplified-base data).
- Native Windows Installer lifecycle: ARP Add/Remove Programs registration,
  MajorUpgrade (Schedule=afterInstallInitialize), Restart Manager handling for
  locked TSF DLLs, native C++ Deferred+Rollback TSF registration Custom Actions,
  Start Menu shortcuts, optional auto-start Feature, and non-elevated post-install
  launch via WixShellExec -> HagemiIME-Launcher.exe.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import urllib.request
import uuid
import xml.etree.ElementTree as ET

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_LOCK_PATH = REPO_ROOT / "installer" / "wix_toolchain.lock.json"
DEFAULT_MSI_DIR = REPO_ROOT / "installer" / "msi"
IDENTITY_HEADER = REPO_ROOT / "native" / "msi_common" / "msi_identity.hpp"

# Must match native/msi_common/msi_identity.hpp::kUpgradeCodeA
UPGRADE_CODE = "{2A2B4CDF-069E-5D3A-9D00-FEA122824710}"
COMPONENT_GUID_NAMESPACE = uuid.UUID("2a2b4cdf-069e-5d3a-9d00-fea122824710")

EXPECTED_WIX_VERSION = "5.0.2"
EXPECTED_WIX_PACKAGES = (
    "WixToolset.Sdk",
    "WixToolset.UI.wixext",
    "WixToolset.Util.wixext",
)

# Required PE executables/DLLs in a valid flat MSI payload: rel_path -> (expected_arch, is_dll)
REQUIRED_PES: dict[str, tuple[str, bool]] = {
    "x64/HagemiIMEx64.dll": ("x64", True),
    "x86/HagemiIME.dll": ("x86", True),
    "x64/WeaselServer.exe": ("x64", False),
    "x64/WeaselDeployer.exe": ("x64", False),
    "x64/hagemi_worker.exe": ("x64", False),
    "x64/rime.dll": ("x64", True),
    "x86/rime.dll": ("x86", True),
    "x64/HagemiIME-Launcher.exe": ("x64", False),
}

REQUIRED_DATA_FILES = (
    "x64/data/default.yaml",
    "x64/data/weasel.yaml",
)

REQUIRED_LICENSE_FILES = (
    "licenses/WEASEL_GPL-3.0.txt",
)

SIMPLIFIED_BASE_REQUIRED_FILES = (
    "default.yaml",
    "key_bindings.yaml",
    "punctuation.yaml",
    "symbols.yaml",
    "stroke.dict.yaml",
    "stroke.schema.yaml",
    "pinyin_simp.dict.yaml",
    "essay-zh-hans.txt",
    "grammar.yaml",
    "zh-hans-t-essay-bgw.gram",
    "hagemi_pinyin_simp.dict.yaml",
    "hagemi_pinyin_simp.schema.yaml",
)

SIMPLIFIED_BASE_LICENSE_NAME = "RIME_PINYIN_SIMP_APACHE-2.0.txt"

ENGLISH_DICT_REQUIRED_FILES = (
    "hagemi_english.dict.yaml",
    "hagemi_english.schema.yaml",
)

ENGLISH_DICT_LICENSE_NAME = "SCOWL_ESDB_LICENSE.txt"

HAGEMI_FLUENT_WEASEL_STYLE_BLOCK = """style:
  antialias_mode: default
  ascii_tip_follow_cursor: false
  color_scheme: hagemi_fluent_light
  color_scheme_dark: hagemi_fluent_dark
  font_face: "Microsoft YaHei UI, Microsoft YaHei"
  label_font_face: "Segoe UI"
  comment_font_face: "Microsoft YaHei UI, Microsoft YaHei"
  font_point: 14
  label_font_point: 12
  comment_font_point: 12
  candidate_abbreviate_length: 0
  click_to_capture: false
  horizontal: true
  fullscreen: false
  inline_preedit: true
  preedit_type: composition
  display_tray_icon: false
  label_format: "%s"
  mark_text: ""
  hover_type: hilite
  paging_on_scroll: true
  vertical_auto_reverse: false
  vertical_text: false
  vertical_text_left_to_right: false
  vertical_text_with_wrap: false
  layout:
    type: horizontal
    align_type: center
    max_width: 0
    min_width: 0
    min_height: 0
    max_height: 0
    border_width: 1
    margin_x: 10
    margin_y: 8
    spacing: 8
    candidate_spacing: 14
    hilite_spacing: 4
    hilite_padding: 5
    hilite_padding_x: 8
    hilite_padding_y: 4
    round_corner: 6
    corner_radius: 8
    shadow_radius: 0
    shadow_offset_x: 0
    shadow_offset_y: 0
    linespacing: 0
    baseline: 0
"""

HAGEMI_FLUENT_COLOR_SCHEMES_BLOCK = """  hagemi_fluent_light:
    name: "Hagemi Fluent 浅色 / Hagemi Fluent Light"
    author: "Hagemi_IME"
    color_format: abgr
    back_color: 0xF9F9F9
    border_color: 0xD6D6D6
    text_color: 0x1A1A1A
    hilited_text_color: 0x1A1A1A
    hilited_back_color: 0xEFEFEF
    hilited_candidate_text_color: 0x111111
    hilited_candidate_back_color: 0xF5EBE5
    hilited_candidate_border_color: 0xE6D3C3
    candidate_text_color: 0x1A1A1A
    comment_text_color: 0x5C5C5C
    hilited_comment_text_color: 0xB85F00
    label_color: 0x5C5C5C
    hilited_label_color: 0xB85F00

  hagemi_fluent_dark:
    name: "Hagemi Fluent 深色 / Hagemi Fluent Dark"
    author: "Hagemi_IME"
    color_format: abgr
    back_color: 0x242424
    border_color: 0x3F3F3F
    text_color: 0xF3F3F3
    hilited_text_color: 0xFFFFFF
    hilited_back_color: 0x323232
    hilited_candidate_text_color: 0xFFFFFF
    hilited_candidate_back_color: 0x453D3A
    hilited_candidate_border_color: 0x63544D
    candidate_text_color: 0xF3F3F3
    comment_text_color: 0xA8A8A8
    hilited_comment_text_color: 0xFFCD60
    label_color: 0xA8A8A8
    hilited_label_color: 0xFFCD60
"""


def render_hagemi_weasel_yaml(base_weasel_yaml: str) -> str:
    """Apply Hagemi Microsoft-Pinyin-inspired horizontal Fluent Light/Dark UI defaults."""
    normalized = base_weasel_yaml.replace("\r\n", "\n")
    style_marker = "\nstyle:\n"
    schemes_marker = "\npreset_color_schemes:\n"
    if style_marker in normalized and schemes_marker in normalized:
        s_idx = normalized.index(style_marker)
        p_idx = normalized.index(schemes_marker)
        require(s_idx < p_idx, "Unexpected section ordering in base weasel.yaml")
        prefix = normalized[: s_idx + 1]
        schemes_rest = normalized[p_idx + len(schemes_marker) :]
        return (
            prefix
            + HAGEMI_FLUENT_WEASEL_STYLE_BLOCK
            + "\npreset_color_schemes:\n"
            + HAGEMI_FLUENT_COLOR_SCHEMES_BLOCK
            + "\n"
            + schemes_rest
        )
    # Synthetic minimal weasel.yaml fallback (used in offline unit tests).
    return (
        normalized.rstrip("\n")
        + "\n\n"
        + HAGEMI_FLUENT_WEASEL_STYLE_BLOCK
        + "\npreset_color_schemes:\n"
        + HAGEMI_FLUENT_COLOR_SCHEMES_BLOCK
    )

FORBIDDEN_TOP_LEVEL = frozenset({
    "active",
    "parked",
    "staged",
    ".incoming-copy",
    "runtime-ready.v1",
    "journal.v1",
    "hagemi-install.lock",
    "generation.manifest",
})

FORBIDDEN_NAME_RE = re.compile(
    r"(?:^|/)(?:test_[^/]+|[^/]+_test\.[^/]+|smoke[^/]*|HagemiIME-FirstRun\.exe|first_run(?:/|$))"
    r"|\.(?:pdb|tmp|nsi|nsh|bat|cmd|ps1|vbs|reg)$",
    re.IGNORECASE,
)

REL_PATH_RE = re.compile(r"^[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SHA512_RE = re.compile(r"^[0-9a-f]{128}$")
SEMVER_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")

MAX_FILE_BYTES = 128 * 1024 * 1024


class MsiBuildError(ValueError):
    """Fail-closed validation or build error."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise MsiBuildError(message)


def _reject_duplicate_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
    out: dict[str, object] = {}
    for key, value in pairs:
        if key in out:
            raise MsiBuildError(f"Duplicate JSON key: {key}")
        out[key] = value
    return out


def _is_link_or_reparse(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    return bool(attrs & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0))


def _ensure_safe_tree_path(root: Path, candidate: Path) -> None:
    root_abs = root.resolve()
    require(not _is_link_or_reparse(root), f"Refused symlink/reparse root: {root}")
    cur = candidate
    while True:
        require(not _is_link_or_reparse(cur), f"Refused symlink/reparse path: {cur}")
        if cur == root:
            break
        parent = cur.parent
        require(parent != cur, f"Path escaped root: {candidate}")
        cur = parent
    require(candidate.resolve().is_relative_to(root_abs), f"Path escaped root: {candidate}")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha512_bytes(data: bytes) -> str:
    return hashlib.sha512(data).hexdigest()


def _sha256_file(path: Path) -> tuple[int, str]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            total += len(chunk)
            require(total <= MAX_FILE_BYTES, f"File exceeds max byte cap: {path}")
            h.update(chunk)
    return total, h.hexdigest()


def parse_pe_arch_and_kind(raw: bytes, label: str) -> tuple[str, bool]:
    """Return ('x64'|'x86', is_dll) after validating DOS/PE/COFF/Optional headers."""
    require(len(raw) >= 0x40 and raw[:2] == b"MZ", f"Not a valid PE file: {label}")
    pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
    require(0x40 <= pe_off <= min(len(raw) - 26, 1024 * 1024), f"Invalid PE header offset: {label}")
    require(raw[pe_off : pe_off + 4] == b"PE\x00\x00", f"Invalid PE signature: {label}")
    machine = struct.unpack_from("<H", raw, pe_off + 4)[0]
    characteristics = struct.unpack_from("<H", raw, pe_off + 22)[0]
    magic = struct.unpack_from("<H", raw, pe_off + 24)[0]
    is_dll = bool(characteristics & 0x2000)
    if machine == 0x8664 and magic == 0x020B:
        return "x64", is_dll
    if machine == 0x014C and magic == 0x010B:
        return "x86", is_dll
    raise MsiBuildError(
        f"Unsupported PE machine/magic (0x{machine:04x}/0x{magic:04x}) for {label}"
    )


def validate_msi_version(version: str) -> tuple[int, int, int]:
    m = SEMVER_RE.fullmatch(version)
    require(m is not None, f"MSI version must match Major.Minor.Patch (e.g. 0.1.0), got: {version!r}")
    major, minor, patch = int(m.group(1)), int(m.group(2)), int(m.group(3))
    require(0 <= major <= 255, f"MSI major version out of range 0..255: {major}")
    require(0 <= minor <= 255, f"MSI minor version out of range 0..255: {minor}")
    require(0 <= patch <= 65535, f"MSI patch version out of range 0..65535: {patch}")
    require((major, minor, patch) != (0, 0, 0), "MSI version must not be 0.0.0")
    return major, minor, patch


def verify_upgrade_code_sync(repo_root: Path = REPO_ROOT) -> None:
    header = repo_root / "native" / "msi_common" / "msi_identity.hpp"
    require(header.is_file(), f"Missing MSI identity header: {header}")
    text = header.read_text(encoding="utf-8")
    require(
        f'kUpgradeCodeA[] = "{UPGRADE_CODE}"' in text and f'kUpgradeCodeW[] = L"{UPGRADE_CODE}"' in text,
        "UPGRADE_CODE mismatch between build_msi_installer.py and native/msi_common/msi_identity.hpp",
    )


def load_and_verify_lock(lock_path: Path = DEFAULT_LOCK_PATH, repo_root: Path = REPO_ROOT) -> dict:
    require(lock_path.is_file() and not _is_link_or_reparse(lock_path), f"Missing or unsafe lock file: {lock_path}")
    raw = lock_path.read_text(encoding="utf-8")
    data = json.loads(raw, object_pairs_hook=_reject_duplicate_keys)
    require(isinstance(data, dict), "Lock root must be JSON object")
    require(data.get("schema_version") == 1, "Unsupported wix toolchain lock schema_version")
    require(data.get("tool") == "WiX Toolset", "Unexpected tool name in lock")
    require(data.get("pinned_version") == EXPECTED_WIX_VERSION, "Unexpected pinned WiX version")
    require(data.get("transitive_dependencies") == 0, "Expected zero transitive dependencies")
    require(isinstance(data.get("production_release_ready"), bool), "production_release_ready must be boolean")

    packages = data.get("packages")
    require(isinstance(packages, list) and len(packages) == len(EXPECTED_WIX_PACKAGES),
            f"Lock must pin exactly {len(EXPECTED_WIX_PACKAGES)} WiX packages")
    seen_ids: list[str] = []
    for pkg in packages:
        require(isinstance(pkg, dict), "Package entry must be object")
        pid = pkg.get("id")
        ver = pkg.get("version")
        name = pkg.get("name")
        url = pkg.get("url")
        size = pkg.get("size")
        sha256 = pkg.get("sha256")
        sha512 = pkg.get("sha512")
        source = pkg.get("source")
        require(isinstance(pid, str) and pid in EXPECTED_WIX_PACKAGES, f"Unexpected WiX package id: {pid!r}")
        require(ver == EXPECTED_WIX_VERSION, f"Version drift for {pid}: {ver!r}")
        lid = pid.lower()
        expected_name = f"{lid}.{ver}.nupkg"
        expected_url = f"https://api.nuget.org/v3-flatcontainer/{lid}/{ver}/{expected_name}"
        require(name == expected_name, f"Package filename mismatch for {pid}: {name!r}")
        require(url == expected_url, f"Package URL must be official NuGet flatcontainer: {url!r}")
        require(isinstance(size, int) and size > 0, f"Invalid package size for {pid}")
        require(isinstance(sha256, str) and SHA256_RE.fullmatch(sha256), f"Invalid SHA-256 for {pid}")
        require(isinstance(sha512, str) and SHA512_RE.fullmatch(sha512), f"Invalid SHA-512 for {pid}")
        require(isinstance(source, str) and source.startswith("https://api.nuget.org/v3/catalog0/"),
                f"Invalid catalog provenance URL for {pid}")
        seen_ids.append(pid)
    require(tuple(seen_ids) == EXPECTED_WIX_PACKAGES, "Package list order/set mismatch")
    verify_upgrade_code_sync(repo_root)
    return data


def fetch_wix_offline_feed(lock_path: Path, dest_dir: Path, repo_root: Path = REPO_ROOT) -> dict:
    lock = load_and_verify_lock(lock_path, repo_root)
    require(not dest_dir.exists() or not _is_link_or_reparse(dest_dir), f"Unsafe destination: {dest_dir}")
    feed_dir = dest_dir / "feed"
    feed_dir.mkdir(parents=True, exist_ok=True)
    _ensure_safe_tree_path(dest_dir, feed_dir)

    verified_entries = []
    for pkg in lock["packages"]:
        target = feed_dir / pkg["name"]
        if target.exists():
            require(target.is_file() and not _is_link_or_reparse(target), f"Unsafe cached file: {target}")
            blob = target.read_bytes()
            if (
                len(blob) == pkg["size"]
                and _sha256_bytes(blob) == pkg["sha256"]
                and _sha512_bytes(blob) == pkg["sha512"]
            ):
                verified_entries.append({"id": pkg["id"], "file": str(target), "cached": True})
                continue
            target.unlink()

        with tempfile.NamedTemporaryFile(dir=feed_dir, prefix=".dl-", suffix=".tmp", delete=False) as tmp:
            tmp_path = Path(tmp.name)
        try:
            with urllib.request.urlopen(pkg["url"], timeout=120) as resp:
                blob = resp.read()
            require(len(blob) == pkg["size"], f"Downloaded size mismatch for {pkg['id']}")
            require(_sha256_bytes(blob) == pkg["sha256"], f"Downloaded SHA-256 mismatch for {pkg['id']}")
            require(_sha512_bytes(blob) == pkg["sha512"], f"Downloaded SHA-512 mismatch for {pkg['id']}")
            tmp_path.write_bytes(blob)
            tmp_path.replace(target)
        except Exception:
            if tmp_path.exists():
                tmp_path.unlink()
            raise
        verified_entries.append({"id": pkg["id"], "file": str(target), "cached": False})

    nuget_cfg = dest_dir / "nuget.config"
    feed_abs = str(feed_dir.resolve())
    cfg_xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        "<configuration>\n"
        "  <packageSources>\n"
        "    <clear />\n"
        f'    <add key="HagemiOfflineWix" value="{_xml_escape(feed_abs)}" />\n'
        "  </packageSources>\n"
        "</configuration>\n"
    )
    nuget_cfg.write_text(cfg_xml, encoding="utf-8", newline="\n")
    return {
        "wix_version": lock["pinned_version"],
        "feed_dir": feed_abs,
        "nuget_config": str(nuget_cfg.resolve()),
        "packages": verified_entries,
    }


def _xml_escape(value: str) -> str:
    return (
        value.replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace('"', "&quot;")
        .replace("'", "&apos;")
    )


def _validate_rel_path(rel: str) -> None:
    require(bool(REL_PATH_RE.fullmatch(rel)), f"Invalid relative payload path: {rel!r}")
    parts = rel.split("/")
    require(all(p not in (".", "..") for p in parts), f"Relative traversal rejected: {rel!r}")
    require(parts[0] not in FORBIDDEN_TOP_LEVEL, f"Forbidden top-level legacy entry: {rel!r}")
    require(not FORBIDDEN_NAME_RE.search(rel), f"Forbidden non-MSI/legacy/test file: {rel!r}")


def audit_flat_payload(payload_dir: Path) -> list[dict[str, object]]:
    """Fail-closed physical audit of a flat MSI payload directory."""
    require(payload_dir.is_dir() and not _is_link_or_reparse(payload_dir),
            f"Payload directory missing or unsafe: {payload_dir}")
    entries: list[dict[str, object]] = []
    seen_lower: set[str] = set()
    by_rel: dict[str, Path] = {}

    for cur_str, dirs, files in os.walk(payload_dir, followlinks=False):
        cur = Path(cur_str)
        _ensure_safe_tree_path(payload_dir, cur)
        dirs.sort()
        files.sort()
        for d in dirs:
            dpath = cur / d
            require(not _is_link_or_reparse(dpath), f"Refused symlink/reparse directory: {dpath}")
            rel_d = dpath.relative_to(payload_dir).as_posix()
            require(rel_d.split("/")[0] not in FORBIDDEN_TOP_LEVEL,
                    f"Forbidden legacy directory in MSI payload: {rel_d}")
        for fname in files:
            fpath = cur / fname
            _ensure_safe_tree_path(payload_dir, fpath)
            rel = fpath.relative_to(payload_dir).as_posix()
            if rel == "payload-manifest.json":
                continue
            _validate_rel_path(rel)
            lower = rel.lower()
            require(lower not in seen_lower, f"Case-insensitive duplicate path: {rel}")
            seen_lower.add(lower)
            size, sha = _sha256_file(fpath)
            require(size > 0, f"Empty file rejected in MSI payload: {rel}")
            by_rel[rel] = fpath
            entries.append({"path": rel, "size": size, "sha256": sha})

    entries.sort(key=lambda item: str(item["path"]))

    # Verify required PEs and actual PE architectures/types.
    for rel, (exp_arch, exp_dll) in REQUIRED_PES.items():
        require(rel in by_rel, f"Missing required MSI binary: {rel}")
        raw = by_rel[rel].read_bytes()
        arch, is_dll = parse_pe_arch_and_kind(raw, rel)
        require(arch == exp_arch, f"Architecture mismatch for {rel}: got {arch}, expected {exp_arch}")
        require(is_dll == exp_dll, f"PE DLL/EXE flag mismatch for {rel}: is_dll={is_dll}, expected {exp_dll}")

    # Verify any additional PE files under x64/ or x86/ match their folder architecture.
    for rel, fpath in by_rel.items():
        if rel.lower().endswith((".dll", ".exe")) and rel not in REQUIRED_PES:
            arch, _ = parse_pe_arch_and_kind(fpath.read_bytes(), rel)
            if rel.startswith("x64/"):
                require(arch == "x64", f"Non-x64 PE inside x64/: {rel} ({arch})")
            elif rel.startswith("x86/"):
                require(arch == "x86", f"Non-x86 PE inside x86/: {rel} ({arch})")

    for rel in REQUIRED_DATA_FILES:
        require(rel in by_rel, f"Missing required Rime data file: {rel}")
    for rel in REQUIRED_LICENSE_FILES:
        require(rel in by_rel, f"Missing required license file: {rel}")

    return entries


def stage_msi_payload(
    source_dir: Path,
    launcher_exe: Path,
    destination: Path,
    version: str,
    drop_legacy_first_run: bool = True,
    simplified_base_dir: Path | None = None,
    english_dict_dir: Path | None = None,
    repo_root: Path = REPO_ROOT,
) -> dict[str, object]:
    """Assemble a clean, audited flat MSI payload tree into a new destination directory."""
    validate_msi_version(version)
    require(source_dir.is_dir() and not _is_link_or_reparse(source_dir),
            f"Source payload directory invalid: {source_dir}")
    require(launcher_exe.is_file() and not _is_link_or_reparse(launcher_exe),
            f"Launcher executable missing or unsafe: {launcher_exe}")
    arch, is_dll = parse_pe_arch_and_kind(launcher_exe.read_bytes(), str(launcher_exe))
    require(arch == "x64" and not is_dll, "HagemiIME-Launcher.exe must be an x64 PE executable")
    require(not destination.exists(), f"Refusing to overwrite existing staging destination: {destination}")

    simp_files: dict[str, Path] = {}
    simp_license_src: Path | None = None
    if simplified_base_dir is not None:
        require(
            simplified_base_dir.is_dir() and not _is_link_or_reparse(simplified_base_dir),
            f"Simplified base directory invalid: {simplified_base_dir}",
        )
        for child in sorted(simplified_base_dir.iterdir(), key=lambda p: p.name):
            _ensure_safe_tree_path(simplified_base_dir, child)
            require(child.is_file(), f"Unexpected subdirectory in simplified base: {child.name}")
            _validate_rel_path(f"x64/data/{child.name}")
            require(child.stat().st_size > 0, f"Empty file in simplified base: {child.name}")
            simp_files[child.name] = child
        for req_name in SIMPLIFIED_BASE_REQUIRED_FILES:
            require(req_name in simp_files, f"Missing required simplified base file: {req_name}")
        simp_license_src = repo_root / "installer" / "licenses" / SIMPLIFIED_BASE_LICENSE_NAME
        require(
            simp_license_src.is_file() and not _is_link_or_reparse(simp_license_src),
            f"Missing Apache-2.0 license for rime-pinyin-simp: {simp_license_src}",
        )

    en_files: dict[str, Path] = {}
    en_license_src: Path | None = None
    if english_dict_dir is not None:
        require(
            english_dict_dir.is_dir() and not _is_link_or_reparse(english_dict_dir),
            f"English dictionary directory invalid: {english_dict_dir}",
        )
        for child in sorted(english_dict_dir.iterdir(), key=lambda p: p.name):
            _ensure_safe_tree_path(english_dict_dir, child)
            require(child.is_file(), f"Unexpected subdirectory in English dictionary: {child.name}")
            _validate_rel_path(f"x64/data/{child.name}")
            require(child.stat().st_size > 0, f"Empty file in English dictionary: {child.name}")
            en_files[child.name] = child
        for req_name in ENGLISH_DICT_REQUIRED_FILES:
            require(req_name in en_files, f"Missing required English dictionary file: {req_name}")
        en_license_src = repo_root / "installer" / "licenses" / ENGLISH_DICT_LICENSE_NAME
        require(
            en_license_src.is_file() and not _is_link_or_reparse(en_license_src),
            f"Missing SCOWL ESDB license: {en_license_src}",
        )

    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".hagemi-msi-stage-", dir=destination.parent) as tmp:
        work = Path(tmp) / "payload"
        work.mkdir()

        for cur_str, dirs, files in os.walk(source_dir, followlinks=False):
            cur = Path(cur_str)
            _ensure_safe_tree_path(source_dir, cur)
            dirs.sort()
            files.sort()
            for fname in files:
                fpath = cur / fname
                _ensure_safe_tree_path(source_dir, fpath)
                rel = fpath.relative_to(source_dir).as_posix()
                if drop_legacy_first_run:
                    if rel == "generation.manifest":
                        continue
                    if rel == "x64/HagemiIME-FirstRun.exe":
                        continue
                    if rel == "x64/HagemiIME-Launcher.exe":
                        continue
                    if rel.startswith("x64/first_run/"):
                        continue
                # When staging the native simplified Chinese base, keep Weasel UI
                # configuration (weasel.yaml) and OpenCC data while replacing all
                # legacy luna_pinyin / essay.txt Rime recipes cleanly.
                if simplified_base_dir is not None and rel.startswith("x64/data/"):
                    if rel != "x64/data/weasel.yaml" and not rel.startswith("x64/data/opencc/"):
                        continue
                # Support normalizing preview DLL names if staging directly from a preview tree.
                target_rel = rel
                if target_rel == "x64/weaselx64.dll":
                    target_rel = "x64/HagemiIMEx64.dll"
                elif target_rel == "x86/weasel.dll":
                    target_rel = "x86/HagemiIME.dll"
                _validate_rel_path(target_rel)
                out_file = work / target_rel
                out_file.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(fpath, out_file)

        if simplified_base_dir is not None:
            data_dir = work / "x64" / "data"
            data_dir.mkdir(parents=True, exist_ok=True)
            for fname, src_file in sorted(simp_files.items()):
                shutil.copyfile(src_file, data_dir / fname)
            assert simp_license_src is not None
            lic_dest = work / "licenses" / SIMPLIFIED_BASE_LICENSE_NAME
            lic_dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(simp_license_src, lic_dest)

            # Apply Hagemi's horizontal Fluent Light/Dark UI defaults to x64/data/weasel.yaml.
            weasel_yaml_path = data_dir / "weasel.yaml"
            require(weasel_yaml_path.is_file(), "Missing x64/data/weasel.yaml in source payload")
            updated_weasel = render_hagemi_weasel_yaml(weasel_yaml_path.read_text(encoding="utf-8"))
            weasel_yaml_path.write_text(updated_weasel, encoding="utf-8", newline="\n")

        if english_dict_dir is not None:
            data_dir = work / "x64" / "data"
            data_dir.mkdir(parents=True, exist_ok=True)
            for fname, src_file in sorted(en_files.items()):
                shutil.copyfile(src_file, data_dir / fname)
            assert en_license_src is not None
            en_lic_dest = work / "licenses" / ENGLISH_DICT_LICENSE_NAME
            en_lic_dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(en_license_src, en_lic_dest)

        # Install the MSI user-session launcher at x64/HagemiIME-Launcher.exe.
        launcher_dest = work / "x64" / "HagemiIME-Launcher.exe"
        launcher_dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(launcher_exe, launcher_dest)

        entries = audit_flat_payload(work)
        dict_base = "hagemi_pinyin_simp" if simplified_base_dir is not None else "legacy_preview"
        en_dict_name = "hagemi_english" if english_dict_dir is not None else "none"
        manifest_obj = {
            "schema_version": 1,
            "installer": "windows-installer-msi",
            "dictionary_base": dict_base,
            "english_dict": en_dict_name,
            "version": version,
            "upgrade_code": UPGRADE_CODE,
            "file_count": len(entries),
            "files": entries,
        }
        manifest_bytes = (json.dumps(manifest_obj, indent=2, sort_keys=True) + "\n").encode("utf-8")
        (work / "payload-manifest.json").write_bytes(manifest_bytes)
        os.replace(work, destination)

    return {
        "destination": str(destination.resolve()),
        "version": version,
        "dictionary_base": dict_base,
        "english_dict": en_dict_name,
        "file_count": len(entries) + 1,
        "payload_manifest_sha256": _sha256_bytes(manifest_bytes),
    }


def _rtf_escape(text: str) -> str:
    out: list[str] = []
    for ch in text:
        code = ord(ch)
        if ch == "\\":
            out.append("\\\\")
        elif ch == "{":
            out.append("\\{")
        elif ch == "}":
            out.append("\\}")
        elif ch == "\r":
            continue
        elif ch == "\n":
            out.append("\\par\n")
        elif 32 <= code <= 126:
            out.append(ch)
        elif code <= 0xFFFF:
            signed = code if code < 32768 else code - 65536
            out.append(f"\\u{signed}?")
        else:
            out.append("?")
    return "".join(out)


def render_license_rtf(repo_root: Path = REPO_ROOT) -> str:
    gpl_path = repo_root / "LICENSE"
    tp_path = repo_root / "THIRD_PARTY_LICENSES.md"
    require(gpl_path.is_file(), f"Missing repository LICENSE: {gpl_path}")
    require(tp_path.is_file(), f"Missing repository THIRD_PARTY_LICENSES.md: {tp_path}")

    header = (
        "Hagemi IME - Windows Input Method\n"
        "License Summary & GNU General Public License v3.0\n"
        "============================================================\n\n"
    )
    tp_text = tp_path.read_text(encoding="utf-8", errors="replace")
    gpl_text = gpl_path.read_text(encoding="utf-8", errors="replace")
    combined = (
        header
        + tp_text
        + "\n\n============================================================\n"
        + "FULL GNU GENERAL PUBLIC LICENSE (GPL-3.0)\n"
        + "============================================================\n\n"
        + gpl_text
    )
    return (
        "{\\rtf1\\ansi\\ansicpg1252\\deff0\\nouicompat\n"
        "{\\fonttbl{\\f0\\fnil\\fcharset0 Consolas;}}\n"
        "\\viewkind4\\uc1\\pard\\f0\\fs18\n"
        + _rtf_escape(combined)
        + "\n}\n"
    )


def _wix_id(prefix: str, rel: str) -> str:
    slug = re.sub(r"[^A-Za-z0-9_]", "_", rel)
    digest = hashlib.sha256(rel.lower().encode("utf-8")).hexdigest()[:10]
    candidate = f"{prefix}_{slug}_{digest}"
    if len(candidate) > 68:
        candidate = f"{prefix}_{slug[:48]}_{digest}"
    return candidate


def _component_guid(rel: str) -> str:
    return "{" + str(uuid.uuid5(COMPONENT_GUID_NAMESPACE, f"file:{rel.lower()}")).upper() + "}"


def _directory_tree(rel_files: list[str]) -> dict:
    tree: dict = {"_files": [], "_dirs": {}}
    for rel in rel_files:
        parts = rel.split("/")
        node = tree
        for seg in parts[:-1]:
            node = node["_dirs"].setdefault(seg, {"_files": [], "_dirs": {}})
        node["_files"].append(rel)
    return tree


def _render_directory_xml(
    node: dict,
    payload_root: Path,
    dir_prefix: str,
    indent: int,
    component_ids: list[str],
    launcher_file_id_out: list[str],
) -> list[str]:
    pad = " " * indent
    lines: list[str] = []
    for rel in sorted(node["_files"]):
        comp_id = _wix_id("Cmp", rel)
        file_id = (
            "File_x64_HagemiIME_Launcher_exe"
            if rel == "x64/HagemiIME-Launcher.exe"
            else _wix_id("Fil", rel)
        )
        if rel == "x64/HagemiIME-Launcher.exe":
            launcher_file_id_out.append(file_id)
        guid = _component_guid(rel)
        src = str((payload_root / rel).resolve())
        component_ids.append(comp_id)
        lines.append(f'{pad}<Component Id="{comp_id}" Guid="{guid}">')
        if rel == "x64/HagemiIME-Launcher.exe":
            lines.append(
                f'{pad}  <File Id="{file_id}" Source="{_xml_escape(src)}" KeyPath="yes">'
            )
            lines.append(
                f'{pad}    <Shortcut Id="ShortcutLaunchHagemi" Directory="HagemiMenuFolder" Name="!(loc.ShortcutLaunchName)" Description="!(loc.ShortcutLaunchDesc)" Arguments="--first-run" WorkingDirectory="INSTALLFOLDER" Advertise="yes" />'
            )
            lines.append(
                f'{pad}    <Shortcut Id="ShortcutDeployHagemi" Directory="HagemiMenuFolder" Name="!(loc.ShortcutDeployName)" Description="!(loc.ShortcutDeployDesc)" Arguments="--deploy" WorkingDirectory="INSTALLFOLDER" Advertise="yes" />'
            )
            lines.append(
                f'{pad}    <Shortcut Id="ShortcutQuitHagemi" Directory="HagemiMenuFolder" Name="!(loc.ShortcutQuitName)" Description="!(loc.ShortcutQuitDesc)" Arguments="--quit" WorkingDirectory="INSTALLFOLDER" Advertise="yes" />'
            )
            lines.append(f"{pad}  </File>")
            lines.append(
                f'{pad}  <RemoveFolder Id="RemoveHagemiMenuFolder" Directory="HagemiMenuFolder" On="uninstall" />'
            )
        else:
            lines.append(
                f'{pad}  <File Id="{file_id}" Source="{_xml_escape(src)}" KeyPath="yes" />'
            )
        lines.append(f"{pad}</Component>")

    for dirname in sorted(node["_dirs"].keys()):
        sub_prefix = f"{dir_prefix}/{dirname}" if dir_prefix else dirname
        dir_id = _wix_id("Dir", sub_prefix)
        lines.append(f'{pad}<Directory Id="{dir_id}" Name="{_xml_escape(dirname)}">')
        lines.extend(
            _render_directory_xml(
                node["_dirs"][dirname],
                payload_root,
                sub_prefix,
                indent + 2,
                component_ids,
                launcher_file_id_out,
            )
        )
        lines.append(f"{pad}</Directory>")
    return lines


def generate_wix_project(
    payload_dir: Path,
    custom_action_dll: Path,
    version: str,
    output_dir: Path,
    culture: str = "zh-CN",
    repo_root: Path = REPO_ROOT,
    msi_dir: Path = DEFAULT_MSI_DIR,
) -> dict[str, object]:
    """Generate deterministic WiX v5 .wixproj, Product.wxs, Files.wxs, and License.rtf."""
    validate_msi_version(version)
    verify_upgrade_code_sync(repo_root)
    require(culture in ("zh-CN", "en-US"), f"Unsupported MSI culture: {culture}")
    require(custom_action_dll.is_file() and not _is_link_or_reparse(custom_action_dll),
            f"Custom action DLL missing or unsafe: {custom_action_dll}")
    ca_arch, ca_is_dll = parse_pe_arch_and_kind(
        custom_action_dll.read_bytes(), str(custom_action_dll)
    )
    require(ca_arch == "x64" and ca_is_dll, "HagemiMsiActions.dll must be an x64 PE DLL")

    entries = audit_flat_payload(payload_dir)
    rel_files = [str(e["path"]) for e in entries]
    manifest_file = payload_dir / "payload-manifest.json"
    if manifest_file.is_file():
        _ensure_safe_tree_path(payload_dir, manifest_file)
        rel_files.append("payload-manifest.json")
    rel_files.sort()

    output_dir.mkdir(parents=True, exist_ok=True)
    _ensure_safe_tree_path(output_dir, output_dir)

    # Copy localization files.
    for loc_name in ("Localization-zh-CN.wxl", "Localization-en-US.wxl"):
        src_loc = msi_dir / loc_name
        require(src_loc.is_file(), f"Missing WiX localization file: {src_loc}")
        shutil.copyfile(src_loc, output_dir / loc_name)

    # Render GPL + third-party RTF license for UI dialog.
    license_rtf = output_dir / "License.rtf"
    license_rtf.write_text(render_license_rtf(repo_root), encoding="ascii", newline="\n")

    component_ids: list[str] = []
    launcher_file_ids: list[str] = []
    tree = _directory_tree(rel_files)
    file_xml_lines = _render_directory_xml(
        tree, payload_dir, "", 6, component_ids, launcher_file_ids
    )
    require(launcher_file_ids == ["File_x64_HagemiIME_Launcher_exe"],
            "Expected exactly one HagemiIME-Launcher.exe file component")

    comp_refs = "\n".join(f'      <ComponentRef Id="{cid}" />' for cid in component_ids)
    files_wxs = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<Wix xmlns="http://wixtoolset.org/schemas/v4/wxs">\n'
        "  <Fragment>\n"
        '    <DirectoryRef Id="INSTALLFOLDER">\n'
        + "\n".join(file_xml_lines)
        + "\n    </DirectoryRef>\n"
        "  </Fragment>\n"
        "  <Fragment>\n"
        '    <ComponentGroup Id="PayloadComponents">\n'
        + comp_refs
        + "\n    </ComponentGroup>\n"
        "  </Fragment>\n"
        "</Wix>\n"
    )
    (output_dir / "Files.wxs").write_text(files_wxs, encoding="utf-8", newline="\n")

    ca_dll_abs = _xml_escape(str(custom_action_dll.resolve()))
    msi_lang = "2052" if culture == "zh-CN" else "1033"
    reg_comp_guid = "{" + str(uuid.uuid5(COMPONENT_GUID_NAMESPACE, "meta:installer-reg")).upper() + "}"
    autostart_comp_guid = "{" + str(uuid.uuid5(COMPONENT_GUID_NAMESPACE, "meta:autostart-run")).upper() + "}"

    product_wxs = f'''<?xml version="1.0" encoding="utf-8"?>
<Wix xmlns="http://wixtoolset.org/schemas/v4/wxs"
     xmlns:ui="http://wixtoolset.org/schemas/v4/wxs/ui">
  <Package Name="!(loc.ProductName)"
           Manufacturer="Hagemi IME Contributors"
           Version="{version}"
           UpgradeCode="{UPGRADE_CODE}"
           Scope="perMachine"
           InstallerVersion="500"
           Compressed="yes"
           Language="{msi_lang}">

    <MediaTemplate EmbedCab="yes" CompressionLevel="high" />

    <!-- Native Windows Installer MajorUpgrade:
         Schedule=afterInstallInitialize cleanly removes old files (or queues
         locked TSF DLLs via Windows PendingFileRenameOperations) before laying
         down the new version, even when upstream PE FileVersions are unchanged.
         Old package's HagemiUnregisterTsf is gated on NOT UPGRADINGPRODUCTCODE
         so TSF registration remains uninterrupted across upgrades. -->
    <MajorUpgrade Schedule="afterInstallInitialize"
                  DowngradeErrorMessage="!(loc.DowngradeError)"
                  AllowSameVersionUpgrades="yes" />

    <!-- Standard Add/Remove Programs (ARP) & Restart Manager metadata -->
    <Property Id="ARPURLINFOABOUT" Value="https://github.com/seventeenlyc/Hagemi_IME" />
    <Property Id="ARPHELPLINK" Value="https://github.com/seventeenlyc/Hagemi_IME/issues" />
    <Property Id="ARPCOMMENTS" Value="Hagemi IME Windows Input Method (GPL-3.0). User dictionaries in %APPDATA%\\HagemiIME\\Rime are preserved on uninstall." />
    <Property Id="ARPNOMODIFY" Value="1" />
    <!-- Disable Windows Restart Manager auto-shutdown so uninstall/upgrade NEVER
         kills external host apps (Explorer, browsers, IDEs, ChatGPT, Antigravity)
         holding TSF DLLs. Our own WeaselServer is stopped gracefully by
         HagemiStopProductRuntime, and locked DLLs fall back to native MSI
         PendingFileRenameOperations / reboot cleanup (exit 3010). -->
    <Property Id="MSIRESTARTMANAGERCONTROL" Value="Disable" />

    <!-- Standard flat Program Files layout (no legacy active/ wrapper) -->
    <StandardDirectory Id="ProgramFiles64Folder">
      <Directory Id="INSTALLFOLDER" Name="HagemiIME">
        <Component Id="InstallerMetadataReg" Guid="{reg_comp_guid}">
          <RegistryKey Root="HKLM" Key="Software\\HagemiIME\\Installer">
            <RegistryValue Name="InstallFolder" Type="string" Value="[INSTALLFOLDER]" KeyPath="yes" />
            <RegistryValue Name="InstalledVersion" Type="string" Value="[ProductVersion]" />
          </RegistryKey>
        </Component>
        <Component Id="AutoStartRunReg" Guid="{autostart_comp_guid}">
          <RegistryValue Root="HKLM"
                         Key="Software\\Microsoft\\Windows\\CurrentVersion\\Run"
                         Name="HagemiIME"
                         Type="string"
                         Value="&quot;[INSTALLFOLDER]x64\\HagemiIME-Launcher.exe&quot; --first-run --quiet"
                         KeyPath="yes" />
        </Component>
      </Directory>
    </StandardDirectory>

    <!-- Start Menu directory (per-machine advertised shortcuts attached to Launcher file component) -->
    <StandardDirectory Id="ProgramMenuFolder">
      <Directory Id="HagemiMenuFolder" Name="Hagemi IME" />
    </StandardDirectory>

    <Feature Id="MainApplication"
             Title="!(loc.MainFeatureTitle)"
             Description="!(loc.MainFeatureDesc)"
             Level="1"
             AllowAbsent="no">
      <ComponentGroupRef Id="PayloadComponents" />
      <ComponentRef Id="InstallerMetadataReg" />
      <Feature Id="AutoStartFeature"
               Title="!(loc.AutoStartFeatureTitle)"
               Description="!(loc.AutoStartFeatureDesc)"
               Level="1">
        <ComponentRef Id="AutoStartRunReg" />
      </Feature>
    </Feature>

    <!-- Standard WiX UI with license agreement, optional feature tree, and
         non-elevated launch checkbox on the ExitDialog -->
    <WixVariable Id="WixUILicenseRtf" Value="License.rtf" />
    <UIRef Id="WixUI_ErrorProgressText" />
    <UI>
      <ui:WixUI Id="WixUI_FeatureTree" />
      <Publish Dialog="ExitDialog"
               Control="Finish"
               Event="DoAction"
               Value="LaunchHagemiAfterInstall"
               Condition="WIXUI_EXITDIALOGOPTIONALCHECKBOX = 1 and NOT Installed" />
    </UI>
    <Property Id="WIXUI_EXITDIALOGOPTIONALCHECKBOXTEXT" Value="!(loc.LaunchAfterInstall)" />
    <Property Id="WIXUI_EXITDIALOGOPTIONALCHECKBOX" Value="1" />
    <Property Id="WixShellExecTarget" Value="[#File_x64_HagemiIME_Launcher_exe]" />
    <CustomAction Id="LaunchHagemiAfterInstall"
                  BinaryRef="Wix4UtilCA_X64"
                  DllEntry="WixShellExec"
                  Impersonate="yes"
                  Return="ignore" />

    <!-- Native C++ MSI Custom Action DLL (static /MT, zero external runtime) -->
    <Binary Id="HagemiMsiActionsBin" SourceFile="{ca_dll_abs}" />

    <CustomAction Id="HagemiStopRuntimeImmediate"
                  BinaryRef="HagemiMsiActionsBin"
                  DllEntry="HagemiStopProductRuntime"
                  Execute="immediate"
                  Impersonate="yes"
                  Return="ignore" />
    <CustomAction Id="HagemiStopRuntimeDeferred"
                  BinaryRef="HagemiMsiActionsBin"
                  DllEntry="HagemiStopProductRuntime"
                  Execute="deferred"
                  Impersonate="no"
                  Return="ignore" />
    <CustomAction Id="HagemiRegisterTsf"
                  BinaryRef="HagemiMsiActionsBin"
                  DllEntry="HagemiRegisterTsf"
                  Execute="deferred"
                  Impersonate="no"
                  Return="check" />
    <CustomAction Id="HagemiRollbackRegisterTsf"
                  BinaryRef="HagemiMsiActionsBin"
                  DllEntry="HagemiRollbackRegisterTsf"
                  Execute="rollback"
                  Impersonate="no"
                  Return="ignore" />
    <CustomAction Id="HagemiUnregisterTsf"
                  BinaryRef="HagemiMsiActionsBin"
                  DllEntry="HagemiUnregisterTsf"
                  Execute="deferred"
                  Impersonate="no"
                  Return="check" />
    <CustomAction Id="HagemiRollbackUnregisterTsf"
                  BinaryRef="HagemiMsiActionsBin"
                  DllEntry="HagemiRollbackUnregisterTsf"
                  Execute="rollback"
                  Impersonate="no"
                  Return="ignore" />

    <SetProperty Id="HagemiStopRuntimeDeferred"
                 Value="INSTALLFOLDER=[INSTALLFOLDER]"
                 Before="HagemiStopRuntimeDeferred"
                 Sequence="execute"
                 Condition="Installed OR WIX_UPGRADE_DETECTED" />
    <SetProperty Id="HagemiRollbackUnregisterTsf"
                 Value="INSTALLFOLDER=[INSTALLFOLDER]"
                 Before="HagemiRollbackUnregisterTsf"
                 Sequence="execute"
                 Condition="REMOVE=&quot;ALL&quot; AND NOT UPGRADINGPRODUCTCODE" />
    <SetProperty Id="HagemiUnregisterTsf"
                 Value="INSTALLFOLDER=[INSTALLFOLDER]"
                 Before="HagemiUnregisterTsf"
                 Sequence="execute"
                 Condition="REMOVE=&quot;ALL&quot; AND NOT UPGRADINGPRODUCTCODE" />
    <SetProperty Id="HagemiRollbackRegisterTsf"
                 Value="INSTALLFOLDER=[INSTALLFOLDER]"
                 Before="HagemiRollbackRegisterTsf"
                 Sequence="execute"
                 Condition="NOT Installed AND NOT UPGRADINGPRODUCTCODE" />
    <SetProperty Id="HagemiRegisterTsf"
                 Value="INSTALLFOLDER=[INSTALLFOLDER]"
                 Before="HagemiRegisterTsf"
                 Sequence="execute"
                 Condition="NOT REMOVE=&quot;ALL&quot;" />

    <InstallExecuteSequence>
      <Custom Action="HagemiStopRuntimeImmediate"
              After="CostFinalize"
              Condition="Installed OR WIX_UPGRADE_DETECTED" />
      <Custom Action="HagemiStopRuntimeDeferred"
              Before="RemoveFiles"
              Condition="Installed OR WIX_UPGRADE_DETECTED" />
      <Custom Action="HagemiRollbackUnregisterTsf"
              Before="HagemiUnregisterTsf"
              Condition="REMOVE=&quot;ALL&quot; AND NOT UPGRADINGPRODUCTCODE" />
      <Custom Action="HagemiUnregisterTsf"
              Before="RemoveFiles"
              Condition="REMOVE=&quot;ALL&quot; AND NOT UPGRADINGPRODUCTCODE" />
      <Custom Action="HagemiRollbackRegisterTsf"
              Before="HagemiRegisterTsf"
              Condition="NOT Installed AND NOT UPGRADINGPRODUCTCODE" />
      <Custom Action="HagemiRegisterTsf"
              After="InstallFiles"
              Condition="NOT REMOVE=&quot;ALL&quot;" />
    </InstallExecuteSequence>
  </Package>
</Wix>
'''
    (output_dir / "Product.wxs").write_text(product_wxs, encoding="utf-8", newline="\n")

    wixproj = f'''<Project Sdk="WixToolset.Sdk/{EXPECTED_WIX_VERSION}">
  <PropertyGroup>
    <OutputType>Package</OutputType>
    <OutputName>HagemiIME-{version}-x64</OutputName>
    <InstallerPlatform>x64</InstallerPlatform>
    <Cultures>{culture}</Cultures>
    <SuppressIces>ICE61</SuppressIces>
    <RestoreIgnoreFailedSources>false</RestoreIgnoreFailedSources>
  </PropertyGroup>
  <ItemGroup>
    <PackageReference Include="WixToolset.UI.wixext" Version="{EXPECTED_WIX_VERSION}" />
    <PackageReference Include="WixToolset.Util.wixext" Version="{EXPECTED_WIX_VERSION}" />
  </ItemGroup>
</Project>
'''
    (output_dir / "HagemiIME.wixproj").write_text(wixproj, encoding="utf-8", newline="\n")

    # Sanity-parse generated XML to catch syntax errors offline.
    for xml_name in ("Product.wxs", "Files.wxs", "HagemiIME.wixproj",
                     "Localization-zh-CN.wxl", "Localization-en-US.wxl"):
        ET.parse(output_dir / xml_name)

    return {
        "project_dir": str(output_dir.resolve()),
        "wixproj": str((output_dir / "HagemiIME.wixproj").resolve()),
        "version": version,
        "culture": culture,
        "upgrade_code": UPGRADE_CODE,
        "component_count": len(component_ids),
    }


def build_msi_offline(
    project_dir: Path,
    wix_cache_dir: Path,
    output_msi: Path,
) -> dict[str, object]:
    """Compile a generated WiX v5 project into an .msi using ONLY the verified offline NuGet feed."""
    wixproj = project_dir / "HagemiIME.wixproj"
    nuget_cfg = wix_cache_dir / "nuget.config"
    packages_dir = wix_cache_dir / "packages"
    require(wixproj.is_file(), f"Missing generated project: {wixproj}")
    require(nuget_cfg.is_file(), f"Missing offline nuget.config: {nuget_cfg}")
    packages_dir.mkdir(parents=True, exist_ok=True)

    # Place nuget.config alongside the project so MSBuild SDK resolver also uses
    # ONLY the verified offline feed (zero network restore).
    shutil.copyfile(nuget_cfg, project_dir / "nuget.config")

    cmd = [
        "dotnet",
        "build",
        str(wixproj),
        "-c",
        "Release",
        "--disable-build-servers",
        f"-p:RestoreConfigFile={nuget_cfg.resolve()}",
        f"-p:RestorePackagesPath={packages_dir.resolve()}",
        "-p:RestoreNoCache=true",
        "-v",
        "minimal",
    ]
    env = dict(os.environ)
    env["NUGET_PACKAGES"] = str(packages_dir.resolve())
    env["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
    env["DOTNET_SKIP_FIRST_TIME_EXPERIENCE"] = "1"

    proc = subprocess.run(cmd, cwd=str(project_dir), env=env, capture_output=True, text=True)
    if proc.returncode != 0:
        raise MsiBuildError(
            f"dotnet build failed (exit {proc.returncode}):\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )

    built_msis = list((project_dir / "bin").rglob("*.msi"))
    require(len(built_msis) == 1, f"Expected exactly 1 built .msi, found {len(built_msis)}: {built_msis}")
    built = built_msis[0]
    output_msi.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(built, output_msi)
    size, sha256 = _sha256_file(output_msi)
    return {
        "msi_path": str(output_msi.resolve()),
        "size_bytes": size,
        "sha256": sha256,
        "upgrade_code": UPGRADE_CODE,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_lock = sub.add_parser("verify-lock", help="Verify WiX 5.0.2 lock and UpgradeCode sync")
    p_lock.add_argument("--lock", type=Path, default=DEFAULT_LOCK_PATH)

    p_fetch = sub.add_parser("fetch-wix", help="Download and hash-verify WiX 5.0.2 offline feed")
    p_fetch.add_argument("--lock", type=Path, default=DEFAULT_LOCK_PATH)
    p_fetch.add_argument("--dest", type=Path, required=True)

    p_stage = sub.add_parser("stage-payload", help="Stage and audit a clean flat MSI payload tree")
    p_stage.add_argument("--source", type=Path, required=True)
    p_stage.add_argument("--launcher", type=Path, required=True)
    p_stage.add_argument("--dest", type=Path, required=True)
    p_stage.add_argument("--version", required=True)
    p_stage.add_argument("--simplified-base", type=Path, default=None,
                         help="Optional staged native simplified Chinese base directory to replace legacy recipes")
    p_stage.add_argument("--english-dict", type=Path, default=None,
                         help="Optional built hagemi_english directory (length >= 4 English fallback dictionary)")

    p_gen = sub.add_parser("generate-project", help="Generate WiX v5 project files offline")
    p_gen.add_argument("--payload", type=Path, required=True)
    p_gen.add_argument("--custom-action-dll", type=Path, required=True)
    p_gen.add_argument("--version", required=True)
    p_gen.add_argument("--output", type=Path, required=True)
    p_gen.add_argument("--culture", default="zh-CN")

    p_build = sub.add_parser("build", help="Compile generated WiX v5 project using offline feed")
    p_build.add_argument("--project", type=Path, required=True)
    p_build.add_argument("--wix-cache", type=Path, required=True)
    p_build.add_argument("--output-msi", type=Path, required=True)

    args = parser.parse_args(argv)
    if args.command == "verify-lock":
        lock = load_and_verify_lock(args.lock)
        print(json.dumps({
            "status": "ok",
            "tool": lock["tool"],
            "pinned_version": lock["pinned_version"],
            "package_count": len(lock["packages"]),
            "upgrade_code": UPGRADE_CODE,
        }, sort_keys=True))
        return 0
    if args.command == "fetch-wix":
        print(json.dumps(fetch_wix_offline_feed(args.lock, args.dest), sort_keys=True))
        return 0
    if args.command == "stage-payload":
        print(json.dumps(stage_msi_payload(
            args.source, args.launcher, args.dest, args.version,
            simplified_base_dir=args.simplified_base,
            english_dict_dir=args.english_dict,
        ), sort_keys=True))
        return 0
    if args.command == "generate-project":
        print(json.dumps(generate_wix_project(
            args.payload, args.custom_action_dll, args.version, args.output, args.culture
        ), sort_keys=True))
        return 0
    if args.command == "build":
        print(json.dumps(build_msi_offline(args.project, args.wix_cache, args.output_msi), sort_keys=True))
        return 0
    return 2


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except MsiBuildError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
