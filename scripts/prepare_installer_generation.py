#!/usr/bin/env python3
"""Stage verified hosted Windows preview assets into an exact generation.manifest layout.

Reuses the existing repository auditors and manifest generator without weakening
any gate or claiming production/distribution readiness:
- scripts/package_release_preview.py (ROOT_FILES, WIN32_FILES, PE_MACHINES, REPO_FILES)
- scripts/verify_preview_release.py (bundle_names)
- scripts/verify_installer_data.py (expected_inventory, verify_data)
- scripts/verify_installer_license_payload.py (TEXTS, verify_license_payload_with_locks)
- scripts/installer_package_slice.py (build_and_verify_manifest, _safe_root, _path_check)
- scripts/generate_generation_manifest.py (MANIFEST, render)

SAFETY BOUNDARY:
- Offline staging & physical inventory audit ONLY.
- Performs NO registry writes, NO TSF registration, NO installer execution,
  NO network access, and NO modifications to existing repo files.
- Always marks complete_distribution_verified=False,
  corresponding_source_verified=False, and production_release_ready=False.
- Prebuilt Lua corresponding-source provenance remains incomplete and is
  explicitly reported as a gap in every output report.
"""

from __future__ import annotations

import argparse
import ctypes
import io
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import sys
import tempfile
from typing import Any
import zipfile

SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import generate_generation_manifest as ggm
import installer_package_slice as ips
import package_release_preview as prp
import verify_installer_data as vid
import verify_installer_license_payload as vilp
import verify_preview_release as vpr

SCHEMA_VERSION = 1
DEFAULT_MAX_ZIP_MEMBERS = 256
DEFAULT_MAX_ENTRY_BYTES = 64 * 1024 * 1024
DEFAULT_MAX_TOTAL_BYTES = 512 * 1024 * 1024
MAX_ARCHIVE_BYTES = 128 * 1024 * 1024
MAX_BUILD_INFO_BYTES = 1 * 1024 * 1024

PREVIEW_EXTRA_FILES = ("PREVIEW_README.txt", "BUILD_INFO.json")
NON_PROD_NAME_RE = re.compile(
    r"(?:^|/)(?:test_[^/]+|[^/]+_test\.[^/]+|smoke[^/]*|install[^/]*|uninstall[^/]*)\b"
    r"|\.(?:pdb|tmp|nsi|nsh|bat|cmd|ps1|vbs|reg)$",
    re.IGNORECASE,
)

# Explicit dual-architecture staging targets for hosted preview binaries.
# x64 binaries live under x64/, x86/Win32 binaries live under x86/.
PE_TARGET_MAP: dict[str, tuple[str, str, str, str]] = {
    # zip_member: (target_path, arch, license_id, license_target)
    "weaselx64.dll": ("x64/weaselx64.dll", "x64", "GPL-3.0 (Weasel)", "licenses/WEASEL_GPL-3.0.txt"),
    "WeaselServer.exe": ("x64/WeaselServer.exe", "x64", "GPL-3.0 (Weasel)", "licenses/WEASEL_GPL-3.0.txt"),
    "WeaselDeployer.exe": ("x64/WeaselDeployer.exe", "x64", "GPL-3.0 (Weasel)", "licenses/WEASEL_GPL-3.0.txt"),
    "hagemi_worker.exe": ("x64/hagemi_worker.exe", "x64", "GPL-3.0 (Hagemi_IME)", "licenses/WEASEL_GPL-3.0.txt"),
    "rime.dll": ("x64/rime.dll", "x64", "BSD-3-Clause (librime)", "licenses/RIME_LIBRARY_LICENSE.txt"),
    "WinSparkle.dll": ("x64/WinSparkle.dll", "x64", "MIT (WinSparkle)", "licenses/WINSPARKLE_COPYING.txt"),
    "weasel.dll": ("x86/weasel.dll", "x86", "GPL-3.0 (Weasel)", "licenses/WEASEL_GPL-3.0.txt"),
    "Win32/rime.dll": ("x86/rime.dll", "x86", "BSD-3-Clause (librime)", "licenses/RIME_LIBRARY_LICENSE.txt"),
    "Win32/WinSparkle.dll": ("x86/WinSparkle.dll", "x86", "MIT (WinSparkle)", "licenses/WINSPARKLE_COPYING.txt"),
    "Win32/WeaselServer.exe": ("x86/WeaselServer.exe", "x86", "GPL-3.0 (Weasel)", "licenses/WEASEL_GPL-3.0.txt"),
    "Win32/WeaselDeployer.exe": ("x86/WeaselDeployer.exe", "x86", "GPL-3.0 (Weasel)", "licenses/WEASEL_GPL-3.0.txt"),
}

KNOWN_HONESTY_GAPS: tuple[str, ...] = (
    "Prebuilt Lua corresponding-source provenance is not yet completely proven.",
    "OpenCC exact bundled version and full license notices remain incomplete.",
    "librime statically linked and transitive runtime dependencies require full closure review.",
    "WinSparkle additional bundled dependencies remain to be audited.",
    "Repository-side partial license payload is NOT included inside the current hosted preview ZIP (must be supplied separately from verified repo commit).",
    "This staging output is preview-only / physical inventory audit; it is NOT a production installer or distribution compliance attestation.",
)

REMEDIATION_HINTS: tuple[str, ...] = (
    "Pin and publish complete corresponding source archive matching the exact prebuilt Lua/librime/OpenCC/WinSparkle binaries.",
    "Extend package_release_preview.py REPO_FILES in a dedicated approved PR to embed reviewed licenses/*.txt directly inside the hosted preview ZIP.",
    "Run isolated Windows CI with VerifiedGeneration::open(staging_dir, manifest_sha256) to verify handle retention, ADS rejection, and exact casing.",
)


class StagingError(ValueError):
    """Raised when any input, archive, audit, or staging gate fails."""


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(root: Path, relative: str, size: int) -> str:
    return _sha256_bytes(vilp.read_stable(root, relative, size, size))


def _validate_sha256_hex(value: str, label: str) -> str:
    if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{64}", value):
        raise StagingError(f"{label} must be an exact 64-character lowercase hex SHA-256")
    return value


def _validate_commit_sha(commit: str) -> str:
    if not isinstance(commit, str) or not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", commit):
        raise StagingError("commit must be an exact 40- or 64-character lowercase hex SHA")
    return commit


def _validate_zip_member_name(name: str) -> None:
    if not isinstance(name, str) or not name or len(name) > 240:
        raise StagingError(f"invalid zip member path length: {name!r}")
    if name.startswith("/") or name.endswith("/") or "\\" in name or ":" in name or "\x00" in name:
        raise StagingError(f"unsafe zip member path: {name!r}")
    parts = name.split("/")
    for part in parts:
        if part in ("", ".", "..") or part.endswith(".") or part.endswith(" "):
            raise StagingError(f"unsafe zip member segment in {name!r}")
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", part):
            raise StagingError(f"unsupported character in zip member path: {name!r}")
        stem = part.split(".", 1)[0].lower()
        if stem in {"con", "prn", "aux", "nul"} or re.fullmatch(r"(?:com|lpt)[0-9]", stem):
            raise StagingError(f"reserved Windows device name in zip member path: {name!r}")
    if NON_PROD_NAME_RE.search(name):
        raise StagingError(f"non-production or disallowed file in preview zip: {name!r}")


def _validate_output_name(name: str) -> None:
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,120}", name) or name in (".", "..") or name.endswith((".", " ")):
        raise StagingError("invalid staging or report output basename")
    stem = name.split(".", 1)[0].lower()
    if stem in {"con", "prn", "aux", "nul"} or re.fullmatch(r"(?:com|lpt)[0-9]", stem):
        raise StagingError("reserved Windows device output name")


def _is_zip_link_or_non_regular(info: zipfile.ZipInfo) -> bool:
    mode = info.external_attr >> 16
    if mode != 0:
        file_type = stat.S_IFMT(mode)
        if file_type not in (0, stat.S_IFREG):
            return True
    return False


def _verify_and_extract_zip(
    zip_path: Path,
    expected_zip_sha256: str,
    extract_dir: Path,
    *,
    max_members: int,
    max_entry_bytes: int,
    max_total_bytes: int,
) -> tuple[dict[str, dict[str, Any]], dict[str, Any]]:
    """Independently authenticate ZIP SHA-256, check member bounds/safety, and extract safely."""
    for value, bound in ((max_members, DEFAULT_MAX_ZIP_MEMBERS),
                         (max_entry_bytes, DEFAULT_MAX_ENTRY_BYTES),
                         (max_total_bytes, DEFAULT_MAX_TOTAL_BYTES)):
        if type(value) is not int or not 1 <= value <= bound:
            raise StagingError("archive bounds must be positive integers at or below the hard caps")

    zip_path = zip_path.absolute()
    ips._safe_root(zip_path.parent)
    st = zip_path.lstat()
    if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1 or getattr(st, "st_file_attributes", 0) & 0x400:
        raise StagingError("preview zip must be a regular, unlinked, non-reparse file")
    # Authenticate the same immutable bytes that ZipFile parses, not a reopened path.
    if not 0 < st.st_size <= MAX_ARCHIVE_BYTES:
        raise StagingError("compressed ZIP size exceeds bound")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(zip_path, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        if (not stat.S_ISREG(opened.st_mode) or
                vid.identity(opened) != vid.identity(st) or opened.st_nlink != 1):
            raise StagingError("preview ZIP identity changed")
        archive_bytes = stream.read(MAX_ARCHIVE_BYTES + 1)
        if (len(archive_bytes) != opened.st_size or len(archive_bytes) > MAX_ARCHIVE_BYTES or
                vid.handle_version(os.fstat(stream.fileno())) != vid.handle_version(opened)):
            raise StagingError("preview ZIP changed while reading")
    actual_zip_sha = _sha256_bytes(archive_bytes)
    if actual_zip_sha != expected_zip_sha256:
        raise StagingError(
            f"preview zip SHA-256 mismatch: expected {expected_zip_sha256}, got {actual_zip_sha}"
        )

    extracted_meta: dict[str, dict[str, Any]] = {}
    seen_casefold: dict[str, str] = {}
    seen_dirs: dict[str, str] = {}
    total_bytes = 0

    try:
        zf = zipfile.ZipFile(io.BytesIO(archive_bytes), "r")
    except (zipfile.BadZipFile, OSError) as exc:
        raise StagingError(f"invalid preview zip: {exc}") from exc

    with zf:
        infos = zf.infolist()
        if not infos:
            raise StagingError("preview zip is empty")
        if len(infos) > max_members:
            raise StagingError(f"zip member count {len(infos)} exceeds limit {max_members}")

        for info in infos:
            if info.is_dir():
                raise StagingError(f"unexpected directory entry in zip: {info.filename!r}")
            if info.flag_bits & 0x1:
                raise StagingError(f"encrypted zip entry rejected: {info.filename!r}")
            if _is_zip_link_or_non_regular(info):
                raise StagingError(f"symlink or non-regular zip entry rejected: {info.filename!r}")
            if info.orig_filename != info.filename:
                raise StagingError("truncated ZIP member name")
            _validate_zip_member_name(info.filename)
            if info.file_size <= 0:
                raise StagingError(f"empty zip entry rejected: {info.filename!r}")
            if info.file_size > max_entry_bytes:
                raise StagingError(
                    f"zip entry {info.filename!r} exceeds entry size limit ({info.file_size} > {max_entry_bytes})"
                )

            cf = info.filename.casefold()
            if cf in seen_casefold:
                raise StagingError(
                    f"duplicate or case-conflicting zip member: {info.filename!r} vs {seen_casefold[cf]!r}"
                )
            if cf in seen_dirs:
                raise StagingError(
                    f"zip member conflicts with directory prefix: {info.filename!r} vs {seen_dirs[cf]!r}"
                )
            seen_casefold[cf] = info.filename

            parts = info.filename.split("/")
            for i in range(1, len(parts)):
                prefix = "/".join(parts[:i])
                pcf = prefix.casefold()
                if pcf in seen_casefold:
                    raise StagingError(
                        f"zip directory prefix conflicts with file: {prefix!r} vs {seen_casefold[pcf]!r}"
                    )
                previous_prefix = seen_dirs.setdefault(pcf, prefix)
                if previous_prefix != prefix:
                    raise StagingError(f"case-conflicting directory prefix: {prefix!r} vs {previous_prefix!r}")

            # BUILD_INFO has a stricter bound; enforce it before any decompression.
            entry_limit = min(max_entry_bytes, MAX_BUILD_INFO_BYTES) if info.filename == "BUILD_INFO.json" else max_entry_bytes
            if info.filename == "BUILD_INFO.json" and info.file_size > entry_limit:
                raise StagingError("BUILD_INFO.json exceeds maximum bound")
            # Read bounded actual uncompressed bytes (never trust declared info.file_size alone).
            with zf.open(info, "r") as stream:
                remaining_budget = max_total_bytes - total_bytes
                read_limit = min(entry_limit, remaining_budget)
                raw = stream.read(read_limit + 1)
            if info.filename == "BUILD_INFO.json" and len(raw) > MAX_BUILD_INFO_BYTES:
                raise StagingError("BUILD_INFO.json exceeds maximum bound")
            if len(raw) == 0:
                raise StagingError(f"empty uncompressed zip entry: {info.filename!r}")
            if len(raw) > max_entry_bytes:
                raise StagingError(
                    f"uncompressed entry {info.filename!r} exceeds max_entry_bytes ({max_entry_bytes})"
                )
            if total_bytes + len(raw) > max_total_bytes:
                raise StagingError(
                    f"total uncompressed bytes exceed max_total_bytes ({max_total_bytes})"
                )
            if len(raw) != info.file_size:
                raise StagingError(
                    f"zip entry {info.filename!r} declared size {info.file_size} != actual {len(raw)}"
                )
            total_bytes += len(raw)

            dest = extract_dir / Path(*parts)
            dest.parent.mkdir(parents=True, exist_ok=True)
            with dest.open("xb") as out:
                out.write(raw)

            extracted_meta[info.filename] = {
                "size": len(raw),
                "sha256": _sha256_bytes(raw),
            }

    bi_meta = extracted_meta.get("BUILD_INFO.json")
    if bi_meta is None:
        raise StagingError("preview zip missing BUILD_INFO.json")
    raw_bi = vilp.read_stable(extract_dir, "BUILD_INFO.json", MAX_BUILD_INFO_BYTES, bi_meta["size"])
    if _sha256_bytes(raw_bi) != bi_meta["sha256"]:
        raise StagingError("BUILD_INFO.json changed after extraction")
    try:
        build_info = json.loads(raw_bi.decode("utf-8"), object_pairs_hook=prp.reject_duplicate_keys)
    except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
        raise StagingError(f"invalid BUILD_INFO.json: {exc}") from exc
    if not isinstance(build_info, dict):
        raise StagingError("BUILD_INFO.json root must be an object")

    return extracted_meta, build_info


def _build_allowlist(expected_data_paths: set[str]) -> set[str]:
    allowed = set(prp.ROOT_FILES) | set(prp.WIN32_FILES)
    allowed.update(expected_data_paths)
    allowed.update("Source/" + p for p in prp.REPO_FILES)
    allowed.update(PREVIEW_EXTRA_FILES)
    return allowed


def _verify_staging_root_exact(
    staging_dir: Path,
    manifest_records: list[dict[str, Any]],
    expected_manifest_bytes: bytes,
) -> None:
    """Re-open and verify staging_dir contains EXACTLY declared members + generation.manifest."""
    ips._safe_root(staging_dir)
    expected_files: dict[str, tuple[int, str]] = {
        ggm.MANIFEST: (len(expected_manifest_bytes), _sha256_bytes(expected_manifest_bytes)),
    }
    expected_dirs: set[str] = set()
    for rec in manifest_records:
        tp = rec["target_path"]
        expected_files[tp] = (rec["size_bytes"], rec["sha256"])
        parts = tp.split("/")
        for i in range(1, len(parts)):
            expected_dirs.add("/".join(parts[:i]))

    actual_files: set[str] = set()
    actual_dirs: set[str] = set()
    for root, dirs, files in os.walk(staging_dir, followlinks=False):
        base = Path(root)
        for d in dirs:
            p = base / d
            if vid.is_reparse(p):
                raise StagingError(f"symlink/reparse directory in staging root: {p}")
            actual_dirs.add(p.relative_to(staging_dir).as_posix())
        for f in files:
            p = base / f
            vid.plain_file_stat(p)
            actual_files.add(p.relative_to(staging_dir).as_posix())

    missing_files = sorted(set(expected_files) - actual_files)
    extra_files = sorted(actual_files - set(expected_files))
    extra_dirs = sorted(actual_dirs - expected_dirs)
    missing_dirs = sorted(expected_dirs - actual_dirs)
    if missing_files or extra_files or extra_dirs or missing_dirs:
        raise StagingError(
            "staging root inventory mismatch: "
            f"missing_files={missing_files} extra_files={extra_files} "
            f"missing_dirs={missing_dirs} extra_dirs={extra_dirs}"
        )

    for rel, (exp_size, exp_sha) in sorted(expected_files.items()):
        p = staging_dir / Path(*rel.split("/"))
        st = vid.plain_file_stat(p)
        if st.st_size != exp_size:
            raise StagingError(f"staged file size mismatch for {rel}: {st.st_size} != {exp_size}")
        actual_sha = _sha256_file(staging_dir, rel, exp_size)
        if actual_sha != exp_sha:
            raise StagingError(f"staged file digest mismatch for {rel}: {actual_sha} != {exp_sha}")


def _copy_verified_file(src: Path, dst: Path, expected_size: int, expected_sha256: str) -> None:
    raw = vilp.read_stable(src.parent, src.name, expected_size, expected_size)
    if len(raw) != expected_size or _sha256_bytes(raw) != expected_sha256:
        raise StagingError(f"source bytes changed before staging: {src}")
    dst.parent.mkdir(parents=True, exist_ok=True)
    with dst.open("xb") as out:
        out.write(raw)


def _publish_no_replace(source: Path, destination: Path) -> None:
    """Atomically publish an isolated sibling directory without replacing any target."""
    if os.name == "nt":
        # On Windows os.rename raises FileExistsError for an existing target.
        os.rename(source, destination)
        return
    if sys.platform.startswith("linux"):
        libc = ctypes.CDLL(None, use_errno=True)
        renameat2 = getattr(libc, "renameat2", None)
        if renameat2 is None:
            raise StagingError("atomic no-replace directory publication unavailable")
        renameat2.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
        renameat2.restype = ctypes.c_int
        if renameat2(-100, os.fsencode(source), -100, os.fsencode(destination), 1) != 0:
            e = ctypes.get_errno()
            raise OSError(e, os.strerror(e), str(destination))
        return
    raise StagingError("atomic no-replace directory publication unavailable")


def prepare_staging(
    *,
    zip_path: Path,
    expected_zip_sha256: str,
    commit: str,
    repo_root: Path,
    staging_dir: Path,
    mode: str = "preview-only",
    allow_extra_sources: bool = False,
    max_members: int = DEFAULT_MAX_ZIP_MEMBERS,
    max_entry_bytes: int = DEFAULT_MAX_ENTRY_BYTES,
    max_total_bytes: int = DEFAULT_MAX_TOTAL_BYTES,
) -> dict[str, Any]:
    """Run full audit and atomically materialize staging_dir with generation.manifest."""
    if mode not in ("strict", "preview-only"):
        raise StagingError(f"unsupported mode: {mode!r}")
    if mode == "strict":
        raise StagingError("strict mode unavailable: corresponding source and license closure unverified")
    if allow_extra_sources:
        raise StagingError("extra sources are forbidden by policy")

    _validate_commit_sha(commit)
    _validate_sha256_hex(expected_zip_sha256, "expected_zip_sha256")

    expected_zip_name, _expected_src_name = vpr.bundle_names(commit)
    repo_root = repo_root.absolute()
    ips._safe_root(repo_root)
    repo_root = repo_root.resolve(strict=True)
    staging_dir = staging_dir.absolute()
    _validate_output_name(staging_dir.name)
    ips._safe_root(staging_dir.parent)
    staging_dir = staging_dir.parent.resolve(strict=True) / staging_dir.name
    if staging_dir.is_relative_to(repo_root):
        raise StagingError("staging output must be outside the repository")
    if staging_dir.exists() or staging_dir.is_symlink():
        raise StagingError(f"refusing to overwrite existing staging_dir: {staging_dir}")

    # Read the locks once through the bounded stable reader. License provenance,
    # data verification and Source lock digests all use these same snapshots.
    license_report, locks, lock_digests = vilp.verify_license_payload_with_locks(repo_root)
    native_lock, production_lock, upstream_lock = locks
    expected_data = vid.expected_inventory(native_lock, production_lock, upstream_lock)
    expected_data_paths = {item["path"] for item in expected_data}
    recipe_data_paths: set[str] = set()
    for recipe in license_report["recipes"]:
        for dt in recipe["data_targets"]:
            recipe_data_paths.add(dt)

    # Reject if any preview ZIP embeds unverified extra sources or misses allowlisted files.
    temp_stage: Path | None = None
    try:
        with tempfile.TemporaryDirectory(prefix="hagemi_039_extract_") as tmp_extract_str:
            extract_dir = Path(tmp_extract_str)
            extracted_meta, build_info = _verify_and_extract_zip(
                zip_path,
                expected_zip_sha256,
                extract_dir,
                max_members=max_members,
                max_entry_bytes=max_entry_bytes,
                max_total_bytes=max_total_bytes,
            )

            # Bind commit SHA strictly against BUILD_INFO.json.
            bi_commit = build_info.get("commit")
            if bi_commit != commit:
                raise StagingError(
                    f"BUILD_INFO.json commit mismatch: expected {commit}, got {bi_commit!r}"
                )

            # Strict member allowlist: reject missing AND unexpected extra files.
            expected_allowlist = _build_allowlist(expected_data_paths)
            actual_members = set(extracted_meta)
            missing = sorted(expected_allowlist - actual_members)
            extra = sorted(actual_members - expected_allowlist)
            if missing or extra:
                raise StagingError(
                    f"preview zip member allowlist mismatch: missing={missing} extra={extra}"
                )

            # Cross-check BUILD_INFO.json file_sha256 against extracted bytes.
            bi_hashes = build_info.get("file_sha256")
            if not isinstance(bi_hashes, dict):
                raise StagingError("BUILD_INFO.json missing file_sha256 object")
            expected_manifest_members = expected_allowlist - set(PREVIEW_EXTRA_FILES)
            if set(bi_hashes) != expected_manifest_members:
                raise StagingError(
                    "BUILD_INFO.json file_sha256 keys do not match exact allowlist members"
                )
            for rel, exp_hash in bi_hashes.items():
                if extracted_meta[rel]["sha256"] != exp_hash:
                    raise StagingError(f"BUILD_INFO.json digest mismatch for {rel}")

            # Verify source bytes against the independently checked-out immutable base.
            for rel in prp.REPO_FILES:
                source_meta = extracted_meta["Source/" + rel]
                if rel in lock_digests:
                    expected_hash = lock_digests[rel]
                else:
                    # Fixed allowlist paths; reject hard links, reparse points,
                    # changed handles and bytes beyond the authenticated size.
                    expected_hash = _sha256_file(repo_root, rel, source_meta["size"])
                if source_meta["sha256"] != expected_hash:
                    raise StagingError(f"preview source byte mismatch for {rel}")

            if (build_info.get("build") != "Windows developer preview" or
                    build_info.get("installation_performed") is not False or
                    build_info.get("cloud_provider_enabled") is not False):
                raise StagingError("preview BUILD_INFO flags mismatch")
            bi_machines = build_info.get("pe_machine")
            if not isinstance(bi_machines, dict) or set(bi_machines) != set(prp.PE_MACHINES):
                raise StagingError("BUILD_INFO PE machine inventory mismatch")

            # Verify PE machine types in BUILD_INFO.json match actual bytes and expectations.
            for rel, allowed_machines in prp.PE_MACHINES.items():
                raw_pe = (extract_dir / Path(*rel.split("/"))).read_bytes()
                actual_machine = prp.pe_machine_bytes(raw_pe, rel)
                if actual_machine not in allowed_machines or bi_machines[rel] != f"0x{actual_machine:04X}":
                    raise StagingError(
                        f"unexpected PE machine for {rel}: 0x{actual_machine:04X}"
                    )

            # Verify exact 68-item static data inventory using verify_installer_data.py.
            data_report = vid.verify_data(extract_dir, native_lock, production_lock, upstream_lock)
            if len(data_report["assets"]) != len(expected_data):
                raise StagingError(
                    f"static data count mismatch: {len(data_report['assets'])} != {len(expected_data)}"
                )

            # Copy the 6 verified upstream license texts into a dedicated subfolder
            # inside our isolated workspace so installer_package_slice can audit
            # every staged asset from one clean source_root without modifying repo_root.
            license_source_root = extract_dir / "_verified_licenses"
            license_source_root.mkdir()
            staged_assets: list[dict[str, Any]] = []
            license_targets_present: set[str] = set()
            authenticated_inputs = dict(extracted_meta)

            for lic_asset in license_report["assets"]:
                src_in_repo = repo_root / Path(*lic_asset["source"].split("/"))
                dst_in_extract = license_source_root / Path(*lic_asset["target"].split("/"))
                _copy_verified_file(src_in_repo, dst_in_extract, lic_asset["size"], lic_asset["sha256"])
                rel_src = f"_verified_licenses/{lic_asset['target']}"
                license_targets_present.add(lic_asset["target"])
                authenticated_inputs[rel_src] = {"size": lic_asset["size"], "sha256": lic_asset["sha256"]}
                staged_assets.append(
                    {
                        "source_path": rel_src,
                        "target_path": lic_asset["target"],
                        "arch": "data",
                        "is_third_party": False,
                    }
                )

            # Preview-only gate: all required reviewed license targets must be present.
            required_licenses = {t[2] for t in vilp.TEXTS}
            missing_licenses = sorted(required_licenses - license_targets_present)
            if missing_licenses:
                raise StagingError(f"missing required license payload texts: {missing_licenses}")

            # Map dual-arch PE binaries into explicit staging target paths.
            for zip_rel, (target_path, arch, lic_id, lic_target) in sorted(PE_TARGET_MAP.items()):
                staged_assets.append(
                    {
                        "source_path": zip_rel,
                        "target_path": target_path,
                        "arch": arch,
                        "is_third_party": True,
                        "license_id": lic_id,
                        "license_file": f"_verified_licenses/{lic_target}",
                    }
                )

            # Map all 68 static data items (data/* -> x64/data/*).
            for data_item in data_report["assets"]:
                target_path = data_item["target"]
                is_recipe = target_path in recipe_data_paths
                entry: dict[str, Any] = {
                    "source_path": data_item["source"],
                    "target_path": target_path,
                    "arch": "data",
                    "is_third_party": is_recipe,
                }
                if is_recipe:
                    entry["license_id"] = "LGPL-3.0 (Rime recipes)"
                    entry["license_file"] = "_verified_licenses/licenses/RIME_RECIPE_LGPL-3.0.txt"
                staged_assets.append(entry)

            # Check duplicate target paths explicitly before handing off to auditor.
            seen_targets: dict[str, str] = {}
            for item in staged_assets:
                k = item["target_path"].casefold()
                if k in seen_targets:
                    raise StagingError(
                        f"duplicate staging target path: {item['target_path']} vs {seen_targets[k]}"
                    )
                seen_targets[k] = item["target_path"]

            # Reuse installer_package_slice.build_and_verify_manifest as the single audit gate.
            audit_report = ips.build_and_verify_manifest({"assets": staged_assets}, extract_dir)
            if audit_report.get("status") != "pass" or audit_report.get("finding_count") != 0:
                raise StagingError(
                    f"installer_package_slice audit failed with {audit_report.get('finding_count')} finding(s): "
                    + json.dumps(audit_report.get("findings", []), ensure_ascii=False)
                )

            # Bind the audit output back to the exact authenticated ZIP/locked
            # license bytes: audit rereads must not silently authorize changed input.
            expected_records = {
                asset["target_path"]: (asset["source_path"],
                    authenticated_inputs[asset["source_path"]]["size"],
                    authenticated_inputs[asset["source_path"]]["sha256"])
                for asset in staged_assets
            }
            actual_records = {
                rec["target_path"]: (rec["source_path"], rec["size_bytes"], rec["sha256"])
                for rec in audit_report["records"]
            }
            if (len(audit_report["records"]) != len(expected_records) or
                    actual_records != expected_records):
                raise StagingError("audited records do not match authenticated input bytes")

            # Export generation.manifest from THAT EXACT passed report.
            manifest_bytes = ggm.render(audit_report)
            manifest_sha256 = _sha256_bytes(manifest_bytes)

            gaps = list(KNOWN_HONESTY_GAPS)

            # Materialize into a sibling temporary staging directory first (atomic publish).
            temp_stage = Path(
                tempfile.mkdtemp(prefix=f".{staging_dir.name}.tmp-", dir=str(staging_dir.parent))
            )
            for rec in audit_report["records"]:
                src = extract_dir / Path(*rec["source_path"].split("/"))
                dst = temp_stage / Path(*rec["target_path"].split("/"))
                _copy_verified_file(src, dst, rec["size_bytes"], rec["sha256"])

            manifest_out = temp_stage / ggm.MANIFEST
            with manifest_out.open("xb") as out:
                out.write(manifest_bytes)

            # Re-verify that the staged root contains EXACTLY manifest records + generation.manifest.
            _verify_staging_root_exact(temp_stage, audit_report["records"], manifest_bytes)

        # The authenticated extraction context must exit successfully before
        # publication. A cleanup exception cannot turn a completed rename into
        # a false "staging_created: false" report.
        if staging_dir.exists() or staging_dir.is_symlink():
            raise StagingError(f"refusing to overwrite existing staging_dir: {staging_dir}")
        _publish_no_replace(temp_stage, staging_dir)
        temp_stage = None

        return {
            "schema_version": SCHEMA_VERSION,
            "status": "pass",
            "mode": mode,
            "scope": "preview_physical_staging_audit_only",
            "commit": commit,
            "expected_zip_name": expected_zip_name,
            "input_zip_name": zip_path.name,
            "input_zip_sha256": expected_zip_sha256,
            "staging_created": True,
            "staging_dir": str(staging_dir),
            "manifest_file": ggm.MANIFEST,
            "manifest_sha256": manifest_sha256,
            "manifest_bytes": len(manifest_bytes),
            "asset_count": audit_report["asset_count"],
            "static_data_count": len(data_report["assets"]),
            "license_text_count": len(license_report["assets"]),
            "pe_asset_count": len(PE_TARGET_MAP),
            "complete_distribution_verified": False,
            "corresponding_source_verified": False,
            "production_release_ready": False,
            "known_gaps": gaps,
            "remediation_hints": list(REMEDIATION_HINTS),
            "findings": [],
        }
    except Exception:
        if temp_stage is not None and temp_stage.exists():
            shutil.rmtree(temp_stage, ignore_errors=True)
        raise


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zip", dest="zip_path", type=Path, required=True, help="Hosted preview ZIP path")
    parser.add_argument(
        "--expected-zip-sha256",
        required=True,
        help="Independently verified 64-hex SHA-256 of the preview ZIP",
    )
    parser.add_argument("--commit", required=True, help="Exact 40- or 64-hex commit SHA")
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=SCRIPTS_DIR.parent,
        help="Verified repository checkout root matching --commit",
    )
    parser.add_argument("--staging-dir", type=Path, required=True, help="Output staging directory (must not exist)")
    parser.add_argument(
        "--mode",
        choices=("strict", "preview-only"),
        default="preview-only",
        help="Audit mode; neither mode claims production release readiness",
    )
    parser.add_argument("--max-members", type=int, default=DEFAULT_MAX_ZIP_MEMBERS)
    parser.add_argument("--max-entry-bytes", type=int, default=DEFAULT_MAX_ENTRY_BYTES)
    parser.add_argument("--max-total-bytes", type=int, default=DEFAULT_MAX_TOTAL_BYTES)
    parser.add_argument("--report-out", type=Path, default=None, help="Optional JSON report output path")
    args = parser.parse_args(argv)

    report_stream = None
    if args.report_out is not None:
        report_path = args.report_out.absolute()
        stage_path = args.staging_dir.absolute()
        try:
            _validate_output_name(report_path.name)
            ips._safe_root(report_path.parent)
            ips._safe_root(stage_path.parent)
            ips._safe_root(args.repo_root.absolute())
            report_path = report_path.parent.resolve(strict=True) / report_path.name
            stage_path = stage_path.parent.resolve(strict=True) / stage_path.name
            if (report_path.parent != stage_path.parent or str(report_path).casefold() == str(stage_path).casefold() or
                    report_path.is_relative_to(args.repo_root.resolve(strict=True))):
                raise StagingError("report must be a new sibling file outside the repository")
            report_stream = report_path.open("xb")
        except (OSError, ValueError) as exc:
            print(f"Unable to reserve report: {exc}", file=sys.stderr)
            return 2
    try:
        report = prepare_staging(
            zip_path=args.zip_path,
            expected_zip_sha256=args.expected_zip_sha256,
            commit=args.commit,
            repo_root=args.repo_root,
            staging_dir=args.staging_dir,
            mode=args.mode,
            max_members=args.max_members,
            max_entry_bytes=args.max_entry_bytes,
            max_total_bytes=args.max_total_bytes,
        )
        exit_code = 0
    except (StagingError, OSError, ValueError, zipfile.BadZipFile, EOFError, RuntimeError) as exc:
        report = {
            "schema_version": SCHEMA_VERSION,
            "status": "fail",
            "mode": args.mode,
            "scope": "preview_physical_staging_audit_only",
            "commit": args.commit if re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", args.commit) else None,
            "input_zip_sha256": args.expected_zip_sha256 if re.fullmatch(r"[0-9a-f]{64}", args.expected_zip_sha256) else None,
            "staging_created": False,
            "complete_distribution_verified": False,
            "corresponding_source_verified": False,
            "production_release_ready": False,
            "error": str(exc),
            "known_gaps": list(KNOWN_HONESTY_GAPS),
            "remediation_hints": list(REMEDIATION_HINTS),
        }
        exit_code = 2

    payload = json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n"
    if report_stream is not None:
        try:
            with report_stream:
                report_stream.write(payload.encode("utf-8"))
        except OSError as exc:
            print(f"Report write failed; inspect stdout for actual staging status: {exc}", file=sys.stderr)
            sys.stdout.write(payload)
            return 2
    sys.stdout.write(payload)
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())