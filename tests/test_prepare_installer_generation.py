#!/usr/bin/env python3
"""Strict unit and integration tests for scripts/prepare_installer_generation.py.

Must pass identically under both normal Python and optimized mode (`python -O`).
Never uses `assert` for test checks so `-O` cannot strip assertions.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

REPO_ROOT = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = REPO_ROOT / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import generate_generation_manifest as ggm
import package_release_preview as prp
import prepare_installer_generation as pig
import verify_installer_license_payload as vilp

COMMIT_SHA = "e8b582996d39167b86c328e8f36d7f7d804a8f3d4591213961ea2c219cfe8985"


def _make_minimal_pe(arch: str, imports: tuple[str, ...] = ("kernel32.dll",)) -> bytes:
    """Build a minimal valid PE32 (x86) or PE32+ (x64) binary with a real import table."""
    is_x64 = arch == "x64"
    machine = 0x8664 if is_x64 else 0x014C
    magic = 0x020B if is_x64 else 0x010B
    opt_size = 240 if is_x64 else 224
    num_sections = 1
    e_lfanew = 0x80
    sec_off = e_lfanew + 4 + 20 + opt_size
    raw_ptr = 0x400
    vaddr = 0x1000

    # Build .rdata import table section
    num_desc = len(imports) + 1
    desc_table_size = num_desc * 20
    name_offset = desc_table_size
    names_blob = bytearray()
    descs = bytearray()
    for dll in imports:
        name_rva = vaddr + name_offset + len(names_blob)
        names_blob.extend(dll.encode("ascii") + b"\x00")
        # IMAGE_IMPORT_DESCRIPTOR: OriginalFirstThunk, TimeDateStamp, ForwarderChain, Name, FirstThunk
        descs.extend(struct.pack("<IIIII", 0, 0, 0, name_rva, 0))
    descs.extend(b"\x00" * 20)
    section_data = bytes(descs) + bytes(names_blob)
    raw_size = max(0x200, ((len(section_data) + 0x1FF) // 0x200) * 0x200)
    padded_section = section_data.ljust(raw_size, b"\x00")

    buf = bytearray(raw_ptr)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, e_lfanew)
    buf[e_lfanew : e_lfanew + 4] = b"PE\x00\x00"
    coff_off = e_lfanew + 4
    struct.pack_into("<HHIIIHH", buf, coff_off, machine, num_sections, 0, 0, 0, opt_size, 0x0102)

    opt_off = coff_off + 20
    struct.pack_into("<H", buf, opt_off, magic)
    if is_x64:
        struct.pack_into("<I", buf, opt_off + 108, 16)
        dd_off = opt_off + 112
    else:
        struct.pack_into("<I", buf, opt_off + 92, 16)
        dd_off = opt_off + 96
    # Entry 1 = IMAGE_DIRECTORY_ENTRY_IMPORT
    struct.pack_into("<II", buf, dd_off + 8, vaddr, desc_table_size)

    # Section header
    buf[sec_off : sec_off + 8] = b".rdata\x00\x00"
    struct.pack_into("<IIII", buf, sec_off + 8, len(section_data), vaddr, raw_size, raw_ptr)
    return bytes(buf) + padded_section


def _create_synthetic_repo(base_dir: Path) -> tuple[Path, dict[str, bytes]]:
    """Create an isolated synthetic repo root passing verify_installer_license_payload & verify_installer_data."""
    repo = base_dir / "repo"
    repo.mkdir()

    # Copy real lock files from REPO_ROOT and rewrite ONLY data blobs to tiny synthetic bytes
    # matching valid git-blob-sha1 / sha256 so tests run offline without network access.
    native = json.loads((REPO_ROOT / "native-dependencies.lock.json").read_text(encoding="utf-8"))
    production = json.loads((REPO_ROOT / "installer/production_data.lock.json").read_text(encoding="utf-8"))
    upstream = json.loads((REPO_ROOT / "upstream.lock.json").read_text(encoding="utf-8"))

    data_bytes: dict[str, bytes] = {}

    def make_blob(rel_path: str) -> tuple[str, int]:
        raw = f"# synthetic {rel_path}\n".encode("utf-8")
        data_bytes[rel_path] = raw
        blob_sha = hashlib.sha1(f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest()
        return blob_sha, len(raw)

    # Rewrite weasel.yaml
    weasel_blob, weasel_size = make_blob(production["weasel"]["path"])
    production["weasel"]["blob"] = weasel_blob
    production["weasel"]["size"] = weasel_size

    # Rewrite all recipe files (exact 29 paths across 7 pinned repos)
    for recipe in native["rime_recipes"]:
        for f in recipe["files"]:
            rel = "data/" + f["path"]
            if rel == "data/default.yaml" and recipe["repo"] == "rime/rime-prelude":
                # Preserve the actual pinned source metadata and produce the
                # exact reviewed projection, not a synthetic default digest.
                from prepare_native_dependencies import project_default_schema
                raw = (REPO_ROOT / "tests/fixtures/rime-prelude-f841557-default.yaml").read_bytes()
                available = {item["path"] for r in native["rime_recipes"] for item in r["files"]}
                data_bytes[rel] = project_default_schema(raw, available)
                continue
            blob_sha, size = make_blob(rel)
            f["blob"] = blob_sha
            f["size"] = size

    # Rewrite all OpenCC files
    for f in production["opencc"]:
        raw = f"# synthetic opencc {f['path']}\n".encode("utf-8")
        data_bytes[f["path"]] = raw
        f["sha256"] = hashlib.sha256(raw).hexdigest()
        f["size"] = len(raw)

    (repo / "native-dependencies.lock.json").write_text(json.dumps(native, indent=2), encoding="utf-8")
    (repo / "installer").mkdir()
    (repo / "installer/production_data.lock.json").write_text(json.dumps(production, indent=2), encoding="utf-8")
    (repo / "upstream.lock.json").write_text(json.dumps(upstream, indent=2), encoding="utf-8")

    # Copy every actual locked license. Missing files fail instead of weakening the test.
    for name, src_rel, _tgt, size, exp_sha, exp_blob, *_rest in vilp.TEXTS:
        src = REPO_ROOT / src_rel
        dst = repo / src_rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if not src.is_file():
            raise ValueError(f"required baseline license missing: {src_rel}")
        shutil.copyfile(src, dst)

    # Repo files referenced by preview ZIP Source/*
    for rel in prp.REPO_FILES:
        dst = repo / rel
        if not dst.exists():
            src = REPO_ROOT / rel
            if not src.is_file():
                raise ValueError(f"required baseline source missing: {rel}")
            shutil.copyfile(src, dst)

    return repo, data_bytes


def _write_preview_zip(
    zip_path: Path,
    repo: Path,
    data_bytes: dict[str, bytes],
    *,
    commit: str = COMMIT_SHA,
    pe_overrides: dict[str, bytes] | None = None,
    extra_entries: list[tuple[str, bytes, int | None]] | None = None,
    omit_members: set[str] | None = None,
    corrupt_build_info: bool = False,
) -> str:
    pe_overrides = pe_overrides or {}
    omit_members = omit_members or set()
    files: dict[str, bytes] = {}

    for zip_rel, (_target, arch, _lic_id, _lic_tgt) in pig.PE_TARGET_MAP.items():
        if zip_rel in omit_members:
            continue
        if zip_rel in pe_overrides:
            files[zip_rel] = pe_overrides[zip_rel]
        else:
            imports = ("kernel32.dll",)
            if zip_rel in ("weaselx64.dll", "weasel.dll", "WeaselServer.exe", "WeaselDeployer.exe", "Win32/WeaselServer.exe", "Win32/WeaselDeployer.exe"):
                imports = ("kernel32.dll", "user32.dll", "rime.dll")
            files[zip_rel] = _make_minimal_pe(arch, imports)

    for txt in ("LICENSE.txt", "README.txt"):
        if txt not in omit_members:
            files[txt] = f"Preview {txt}\n".encode("utf-8")

    for rel, raw in data_bytes.items():
        if rel not in omit_members:
            files[rel] = raw

    for rel in prp.REPO_FILES:
        zrel = "Source/" + rel
        if zrel not in omit_members:
            files[zrel] = (repo / rel).read_bytes()

    file_sha256 = {k: hashlib.sha256(v).hexdigest() for k, v in sorted(files.items())}
    pe_machine = {k: f"0x{(0x8664 if pig.PE_TARGET_MAP[k][1] == 'x64' else 0x014C):04X}" for k in pig.PE_TARGET_MAP if k in files}
    build_info = {
        "commit": "0" * 64 if corrupt_build_info else commit,
        "build": "Windows developer preview",
        "installation_performed": False,
        "cloud_provider_enabled": False,
        "pe_machine": pe_machine,
        "file_sha256": file_sha256,
    }

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for rel in sorted(files):
            info = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = (stat.S_IFREG | 0o644) << 16
            zf.writestr(info, files[rel])
        if "PREVIEW_README.txt" not in omit_members:
            zf.writestr("PREVIEW_README.txt", b"experimental preview only\n")
        if "BUILD_INFO.json" not in omit_members:
            zf.writestr("BUILD_INFO.json", json.dumps(build_info, indent=2, sort_keys=True).encode("utf-8"))
        for name, data, mode in extra_entries or []:
            info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            if mode is not None:
                info.external_attr = mode << 16
            zf.writestr(info, data)

    return hashlib.sha256(zip_path.read_bytes()).hexdigest()


class PrepareInstallerGenerationTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="test_hagemi_039_")
        self.tmp = Path(self._tmp.name).resolve(strict=True)
        self.repo, self.data_bytes = _create_synthetic_repo(self.tmp)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def _assert_no_staging_leftovers(self, staging_dir: Path) -> None:
        self.assertFalse(staging_dir.exists(), f"staging_dir must not exist on failure: {staging_dir}")
        leftovers = [p.name for p in staging_dir.parent.iterdir() if p.name.startswith(f".{staging_dir.name}.tmp-")]
        self.assertEqual(leftovers, [], f"temporary staging directories leaked: {leftovers}")

    def test_happy_path_manifest_matches_actual_members_and_digest(self) -> None:
        zip_path = self.tmp / "preview.zip"
        zip_sha = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "staging_ok"

        report = pig.prepare_staging(
            zip_path=zip_path,
            expected_zip_sha256=zip_sha,
            commit=COMMIT_SHA,
            repo_root=self.repo,
            staging_dir=staging,
            mode="preview-only",
        )

        self.assertEqual(report["status"], "pass")
        self.assertTrue(report["staging_created"])
        self.assertFalse(report["complete_distribution_verified"])
        self.assertFalse(report["corresponding_source_verified"])
        self.assertFalse(report["production_release_ready"])
        self.assertTrue(any("Lua" in g for g in report["known_gaps"]))

        manifest_path = staging / ggm.MANIFEST
        self.assertTrue(manifest_path.is_file())
        manifest_bytes = manifest_path.read_bytes()
        self.assertEqual(hashlib.sha256(manifest_bytes).hexdigest(), report["manifest_sha256"])

        lines = manifest_bytes.decode("ascii").splitlines()
        self.assertEqual(lines[0], "HAGEMI-GENERATION-1")
        listed_paths = set()
        for line in lines[1:]:
            sha, size_s, rel = line.split("\t")
            listed_paths.add(rel)
            fp = staging / Path(*rel.split("/"))
            self.assertTrue(fp.is_file())
            self.assertEqual(fp.stat().st_size, int(size_s))
            self.assertEqual(hashlib.sha256(fp.read_bytes()).hexdigest(), sha)

        actual_files = {
            p.relative_to(staging).as_posix()
            for p in staging.rglob("*")
            if p.is_file()
        }
        self.assertEqual(actual_files, listed_paths | {ggm.MANIFEST})
        self.assertEqual(len(listed_paths), report["asset_count"])

    def test_zip_sha256_mismatch_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "staging_bad_sha"

        with self.assertRaisesRegex(pig.StagingError, "SHA-256 mismatch"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256="a" * 64,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_extra_file_in_zip_rejected(self) -> None:
        zip_path = self.tmp / "preview_extra.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            extra_entries=[("unexpected_extra.txt", b"extra", stat.S_IFREG | 0o644)],
        )
        staging = self.tmp / "staging_extra"
        with self.assertRaisesRegex(pig.StagingError, "allowlist mismatch"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_non_production_test_file_rejected(self) -> None:
        zip_path = self.tmp / "preview_testfile.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            extra_entries=[("smoke_runner.exe", b"MZ", stat.S_IFREG | 0o644)],
        )
        staging = self.tmp / "staging_testfile"
        with self.assertRaisesRegex(pig.StagingError, "non-production"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_duplicate_and_case_conflict_rejected(self) -> None:
        zip_path = self.tmp / "preview_dup.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            extra_entries=[("README.TXT", b"dup case", stat.S_IFREG | 0o644)],
        )
        staging = self.tmp / "staging_dup"
        with self.assertRaisesRegex(pig.StagingError, "duplicate or case-conflicting"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_file_dir_path_conflict_rejected(self) -> None:
        zip_path = self.tmp / "preview_conflict.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            extra_entries=[("README.txt/child.txt", b"conflict", stat.S_IFREG | 0o644)],
        )
        staging = self.tmp / "staging_conflict"
        with self.assertRaisesRegex(pig.StagingError, "conflicts with"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_architecture_mismatch_rejected(self) -> None:
        zip_path = self.tmp / "preview_bad_arch.zip"
        # Put an x86 PE inside weaselx64.dll
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            pe_overrides={"weaselx64.dll": _make_minimal_pe("x86", ("kernel32.dll", "user32.dll", "rime.dll"))},
        )
        staging = self.tmp / "staging_bad_arch"
        with self.assertRaisesRegex(pig.StagingError, "unexpected PE machine"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_missing_data_item_rejected(self) -> None:
        zip_path = self.tmp / "preview_missing_data.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            omit_members={"data/essay.txt"},
        )
        staging = self.tmp / "staging_missing_data"
        with self.assertRaisesRegex(pig.StagingError, "allowlist mismatch"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_missing_license_text_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        zip_sha = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        (self.repo / "installer/licenses/WINSPARKLE_COPYING.txt").unlink()
        staging = self.tmp / "staging_missing_lic"
        with self.assertRaises(FileNotFoundError):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_zip_bomb_member_limit_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        zip_sha = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "staging_many"
        with self.assertRaisesRegex(pig.StagingError, "member count"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
                max_members=5,
            )
        self._assert_no_staging_leftovers(staging)

    def test_zip_bomb_total_bytes_limit_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        zip_sha = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "staging_huge"
        with self.assertRaisesRegex(pig.StagingError, "max_total_bytes"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
                max_total_bytes=1024,
            )
        self._assert_no_staging_leftovers(staging)

    def test_path_traversal_in_zip_rejected(self) -> None:
        zip_path = self.tmp / "preview_trav.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            extra_entries=[("../escape.txt", b"boom", stat.S_IFREG | 0o644)],
        )
        staging = self.tmp / "staging_trav"
        with self.assertRaisesRegex(pig.StagingError, "unsafe zip member"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_symlink_in_zip_rejected(self) -> None:
        zip_path = self.tmp / "preview_sym.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            extra_entries=[("evil_link.txt", b"/etc/passwd", stat.S_IFLNK | 0o777)],
        )
        staging = self.tmp / "staging_sym"
        with self.assertRaisesRegex(pig.StagingError, "symlink"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_commit_mismatch_rejected(self) -> None:
        zip_path = self.tmp / "preview_bad_commit.zip"
        zip_sha = _write_preview_zip(
            zip_path,
            self.repo,
            self.data_bytes,
            corrupt_build_info=True,
        )
        staging = self.tmp / "staging_bad_commit"
        with self.assertRaisesRegex(pig.StagingError, "commit mismatch"):
            pig.prepare_staging(
                zip_path=zip_path,
                expected_zip_sha256=zip_sha,
                commit=COMMIT_SHA,
                repo_root=self.repo,
                staging_dir=staging,
            )
        self._assert_no_staging_leftovers(staging)

    def test_archive_parser_receives_authenticated_bytes(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        original_zip = zipfile.ZipFile
        def parse_authenticated(source, *args, **kwargs):
            zip_path.write_bytes(b"replaced after authentication")
            return original_zip(source, *args, **kwargs)
        with mock.patch.object(pig.zipfile, "ZipFile", side_effect=parse_authenticated):
            report = pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest,
                                         commit=COMMIT_SHA, repo_root=self.repo,
                                         staging_dir=self.tmp / "authenticated")
        self.assertEqual(report["input_zip_sha256"], digest)
        self.assertEqual(report["status"], "pass")

    def test_hard_caps_cannot_be_relaxed(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "caps"
        with self.assertRaisesRegex(pig.StagingError, "hard caps"):
            pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest, commit=COMMIT_SHA,
                                repo_root=self.repo, staging_dir=staging, max_members=1000000)
        self._assert_no_staging_leftovers(staging)

    def test_strict_mode_rejects_unverified_closure(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "strict"
        with self.assertRaisesRegex(pig.StagingError, "strict mode unavailable"):
            pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest, commit=COMMIT_SHA,
                                repo_root=self.repo, staging_dir=staging, mode="strict")
        self._assert_no_staging_leftovers(staging)

    def test_source_bytes_must_match_independent_base(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        readme = self.repo / "README.md"
        raw = readme.read_bytes()
        readme.write_bytes(bytes([raw[0] ^ 1]) + raw[1:])
        staging = self.tmp / "source_mismatch"
        with self.assertRaisesRegex(pig.StagingError, "preview source byte mismatch"):
            pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest, commit=COMMIT_SHA,
                                repo_root=self.repo, staging_dir=staging)
        self._assert_no_staging_leftovers(staging)

    def test_build_info_limit_rejected_before_decompression(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes,
            omit_members={"BUILD_INFO.json"},
            extra_entries=[("BUILD_INFO.json", b"x" * (pig.MAX_BUILD_INFO_BYTES + 1), None)])
        staging = self.tmp / "oversized_build_info"
        original = zipfile.ZipFile.open
        def reject_open(archive, name, *args, **kwargs):
            if getattr(name, "filename", name) == "BUILD_INFO.json":
                self.fail("oversized BUILD_INFO was opened")
            return original(archive, name, *args, **kwargs)
        with mock.patch.object(zipfile.ZipFile, "open", reject_open):
            with self.assertRaisesRegex(pig.StagingError, "BUILD_INFO.json exceeds"):
                pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest,
                    commit=COMMIT_SHA, repo_root=self.repo, staging_dir=staging)
        self._assert_no_staging_leftovers(staging)

    def test_stable_lock_snapshots_read_once(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        sources = ["native-dependencies.lock.json", "installer/production_data.lock.json", "upstream.lock.json"]
        with mock.patch.object(vilp, "read_stable", wraps=vilp.read_stable) as read:
            with mock.patch.object(pig.vid, "load_lock", side_effect=AssertionError("unbounded lock read")):
                report = pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest,
                    commit=COMMIT_SHA, repo_root=self.repo, staging_dir=self.tmp / "single_locks")
        self.assertEqual(report["status"], "pass")
        self.assertEqual([call.args[1] for call in read.call_args_list
                          if call.args[0] == self.repo and call.args[1] in sources], sources)

    def test_source_hardlink_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        source = self.repo / "README.md"
        os.link(source, self.tmp / "hardlink")
        staging = self.tmp / "linked_source"
        with self.assertRaisesRegex(ValueError, "linked data member"):
            pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest,
                commit=COMMIT_SHA, repo_root=self.repo, staging_dir=staging)
        self._assert_no_staging_leftovers(staging)

    def test_source_handle_change_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        target = (self.repo / "README.md").stat()
        original = vilp.handle_version
        calls = 0
        def differing_version(info):
            nonlocal calls
            version = original(info)
            if vilp.identity(info) == vilp.identity(target):
                calls += 1
                return (*version, calls)
            return version
        staging = self.tmp / "changed_handle"
        with mock.patch.object(vilp, "handle_version", differing_version):
            with self.assertRaisesRegex(ValueError, "identity changed"):
                pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest,
                    commit=COMMIT_SHA, repo_root=self.repo, staging_dir=staging)
        self._assert_no_staging_leftovers(staging)

    def test_casefold_report_collision_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        stage = self.tmp / "Stage"
        report = self.tmp / "stage"
        rc = pig.main(["--zip", str(zip_path), "--expected-zip-sha256", digest,
                       "--commit", COMMIT_SHA, "--repo-root", str(self.repo),
                       "--staging-dir", str(stage), "--report-out", str(report)])
        self.assertEqual(rc, 2)
        self.assertFalse(report.exists())
        self._assert_no_staging_leftovers(stage)

    def test_invalid_digest_not_echoed_in_report(self) -> None:
        zip_path = self.tmp / "preview.zip"
        _write_preview_zip(zip_path, self.repo, self.data_bytes)
        stage = self.tmp / "invalid_digest"
        report = self.tmp / "invalid_digest.json"
        invalid = "not-a-digest" * 500
        rc = pig.main(["--zip", str(zip_path), "--expected-zip-sha256", invalid,
                       "--commit", COMMIT_SHA, "--repo-root", str(self.repo),
                       "--staging-dir", str(stage), "--report-out", str(report)])
        self.assertEqual(rc, 2)
        result = json.loads(report.read_text(encoding="utf-8"))
        self.assertIsNone(result["input_zip_sha256"])
        self.assertNotIn(invalid, report.read_text(encoding="utf-8"))
        self._assert_no_staging_leftovers(stage)

    def test_publish_does_not_replace_existing_directory(self) -> None:
        source = self.tmp / "source_stage"
        source.mkdir()
        (source / "file").write_text("source")
        target = self.tmp / "target_stage"
        target.mkdir()
        with self.assertRaises(OSError):
            pig._publish_no_replace(source, target)
        self.assertTrue(source.is_dir())
        self.assertEqual(list(target.iterdir()), [])

    def test_report_cannot_overwrite_input(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "report_collision"
        rc = pig.main(["--zip", str(zip_path), "--expected-zip-sha256", digest,
                       "--commit", COMMIT_SHA, "--repo-root", str(self.repo),
                       "--staging-dir", str(staging), "--report-out", str(zip_path)])
        self.assertEqual(rc, 2)
        self.assertEqual(hashlib.sha256(zip_path.read_bytes()).hexdigest(), digest)
        self._assert_no_staging_leftovers(staging)

    def test_audit_records_must_match_authenticated_input(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "mutated"
        original = pig.ips.build_and_verify_manifest
        def changed_before_audit(spec, root):
            pe = root / "hagemi_worker.exe"
            raw = bytearray(pe.read_bytes())
            raw[-1] ^= 1
            pe.write_bytes(raw)
            return original(spec, root)
        with mock.patch.object(pig.ips, "build_and_verify_manifest", side_effect=changed_before_audit):
            with self.assertRaisesRegex(pig.StagingError, "audited records do not match"):
                pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest, commit=COMMIT_SHA,
                                    repo_root=self.repo, staging_dir=staging)
        self._assert_no_staging_leftovers(staging)

    def test_extraction_cleanup_failure_prevents_publication(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "cleanup_failure"
        original_temp = tempfile.TemporaryDirectory
        class FailedCleanup:
            def __init__(self, *args, **kwargs):
                self.inner = original_temp(*args, **kwargs)
            def __enter__(self):
                return self.inner.__enter__()
            def __exit__(self, *args):
                self.inner.__exit__(*args)
                raise OSError("injected extraction cleanup failure")
        with mock.patch.object(pig.tempfile, "TemporaryDirectory", FailedCleanup):
            with self.assertRaisesRegex(OSError, "cleanup failure"):
                pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest, commit=COMMIT_SHA,
                                    repo_root=self.repo, staging_dir=staging)
        self._assert_no_staging_leftovers(staging)

    @unittest.skipUnless(sys.platform == "win32", "Windows junction verification")
    def test_windows_repo_junction_rejected(self) -> None:
        zip_path = self.tmp / "preview.zip"
        digest = _write_preview_zip(zip_path, self.repo, self.data_bytes)
        junction = self.tmp / "repo_link"
        subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(junction), str(self.repo)],
                       check=True, capture_output=True, timeout=15)
        staging = self.tmp / "junction_output"
        try:
            with self.assertRaises(ValueError):
                pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=digest, commit=COMMIT_SHA,
                                    repo_root=junction, staging_dir=staging)
            self._assert_no_staging_leftovers(staging)
        finally:
            junction.rmdir()
        self.assertTrue(self.repo.is_dir())

    def test_output_names_reject_ads_device_and_trailing_dots(self) -> None:
        for name in ("existing.txt:audit", "NUL.txt", "COM1", "output.", "name ", "../escape"):
            with self.subTest(name=name), self.assertRaises(pig.StagingError):
                pig._validate_output_name(name)

    def test_cli_failure_writes_fail_report_and_no_staging(self) -> None:
        zip_path = self.tmp / "preview.zip"
        _write_preview_zip(zip_path, self.repo, self.data_bytes)
        staging = self.tmp / "staging_cli_fail"
        report_out = self.tmp / "report_fail.json"
        rc = pig.main(
            [
                "--zip", str(zip_path),
                "--expected-zip-sha256", "b" * 64,
                "--commit", COMMIT_SHA,
                "--repo-root", str(self.repo),
                "--staging-dir", str(staging),
                "--report-out", str(report_out),
            ]
        )
        self.assertEqual(rc, 2)
        self._assert_no_staging_leftovers(staging)
        data = json.loads(report_out.read_text(encoding="utf-8"))
        self.assertEqual(data["status"], "fail")
        self.assertFalse(data["staging_created"])
        self.assertFalse(data["production_release_ready"])


if __name__ == "__main__":
    unittest.main(verbosity=2)