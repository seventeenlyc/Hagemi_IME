#!/usr/bin/env python3
"""Same-commit 91-member hosted candidate only; never execute/install/publish."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import struct
import tempfile

import build_real_nsis_payload as payload
import generate_generation_manifest as ggm
import installer_package_slice as ips
import prepare_first_run_payload as first
import prepare_installer_generation as pig
import verify_installer_license_payload as vilp
from verify_native_msvc_runtime import dynamic_msvc_import
from preview_dependency_audit import SYSTEM_DLL_ALLOWLIST, _validate_dll_name

WRAPPER = "scripts/enable_installed_tip.ps1"
LAUNCHER = "HagemiIME-FirstRun.exe"
SOURCES = ("native/first_run/first_run_main.cpp",
           "native/first_run/ordinary_runtime.hpp",
           "native/first_run/CMakeLists.txt",
           "src/runtime_gate/windows_runtime_gate.hpp",
           "src/runtime_gate/windows_runtime_control.hpp", WRAPPER)
SYSTEM_DLLS = frozenset(("kernel32.dll", "kernelbase.dll", "ntdll.dll",
    "advapi32.dll", "bcrypt.dll", "ole32.dll", "oleaut32.dll", "shell32.dll",
    "shlwapi.dll", "user32.dll", "ucrtbase.dll", "combase.dll"))
# Only exact API-set names already approved by the runtime audit.
API_SET_DLLS = frozenset(n for n in SYSTEM_DLL_ALLOWLIST
    if n.startswith(("api-ms-win-core-", "api-ms-win-crt-")))
LAUNCHER_MAX = 32 * 1024 * 1024

def committed_input(repo: Path, commit: str, name: str) -> tuple[dict, bytes]:
    listing = first.git_bytes(repo, "ls-tree", "-z", commit, "--", name)
    m = re.fullmatch(rb"100644 blob ([0-9a-f]{40}|[0-9a-f]{64})\t" +
                     re.escape(name.encode("ascii")) + rb"\x00", listing)
    if not m or len(m[1]) != len(commit):
        raise ValueError("missing exact committed input: " + name)
    blob = m[1].decode("ascii")
    raw = first.git_bytes(repo, "cat-file", "blob", blob)
    if not 0 < len(raw) <= first.MODULE_MAX:
        raise ValueError("invalid source length")
    if vilp.read_stable(repo, name, first.MODULE_MAX, len(raw)) != raw:
        raise ValueError("working source differs from pinned commit: " + name)
    return {"source_path":name,"source_blob":blob,"sha256":first.digest(raw),
            "size_bytes":len(raw)}, raw

def clean_sources(repo: Path, commit: str) -> list[tuple[dict,bytes]]:
    first.check_checkout(repo, commit)
    if first.git_bytes(repo, "status", "--porcelain", "--untracked-files=all"):
        raise ValueError("canonical launcher checkout must stay clean")
    return [committed_input(repo, commit, name) for name in SOURCES]

def launcher_bytes(path: Path, expected: str) -> tuple[dict, bytes]:
    if path.name != LAUNCHER or path.parent.name != "Release":
        raise ValueError("only the fixed Release launcher is accepted")
    if not re.fullmatch("[0-9a-f]{64}", expected):
        raise ValueError("exact launcher SHA-256 required")
    ips._safe_root(path.parent)
    raw = vilp.read_stable(path.parent, path.name, LAUNCHER_MAX)
    if first.digest(raw) != expected:
        raise ValueError("launcher binary hash mismatch")
    pe = ips.parse_pe_bytes(raw)
    off, = struct.unpack_from("<I", raw, 0x3c)
    flags, = struct.unpack_from("<H", raw, off+22)
    if pe["arch"] != "x64" or not flags & 2 or flags & 0x2000:
        raise ValueError("launcher must be a native x64 executable, not DLL")
    deps = pe["imports"]+pe["delay_imports"]
    if not deps or any(not _validate_dll_name(n)[0] or dynamic_msvc_import(n) or
           n.lower() not in SYSTEM_DLLS | API_SET_DLLS
           for n in deps):
        raise ValueError("launcher has undeclared or dynamic MSVC import")
    return {"target_path":"x64/"+LAUNCHER,"sha256":expected,"size_bytes":len(raw),
            "pe":pe}, raw

def prepare(zip_path: Path, zip_sha: str, commit: str, runtime_repo: Path,
            source_repo: Path, launcher: Path, launcher_sha: str,
            destination: Path) -> dict:
    zip_path, runtime_repo, source_repo, launcher, destination = (
        p.absolute() for p in (zip_path,runtime_repo,source_repo,launcher,destination))
    ips._safe_root(destination.parent)
    if destination.exists() or destination.is_symlink():
        raise ValueError("destination must not exist")
    for root in (runtime_repo,source_repo,launcher,zip_path):
        if destination==root or destination in root.parents or root in destination.parents:
            raise ValueError("separate source and output required")
    sources = clean_sources(source_repo, commit)
    exe, executable = launcher_bytes(launcher, launcher_sha)
    wrapper, wrapper_raw = sources[-1]
    wrapper = {**wrapper,"target_path":"x64/first_run/enable_installed_tip.ps1"}
    with tempfile.TemporaryDirectory(prefix=".hagemi-launcher-payload-",dir=destination.parent) as temp:
        work = Path(temp)
        staged, final = work/"first89", work/"first91"
        original = first.prepare_first_run_payload(zip_path,zip_sha,commit,runtime_repo,staged,
                                                  module_repo=source_repo)
        if (original["scope"]!="first_run_candidate_staging_only" or original["commit"]!=commit or
            original["runtime_zip_sha256"]!=zip_sha or original["asset_count"]!=89 or
            original["runtime_asset_count"]!=85 or original["production_release_ready"] is not False):
            raise ValueError("89-member source report mismatch")
        raw, rows = payload.read_manifest(staged, original["registered_candidate_manifest_sha256"])
        old_modules = {r["target_path"] for r in rows if r["target_path"].startswith("x64/first_run/")}
        if len(rows)!=89 or old_modules!={"x64/first_run/"+n for n in first.MODULES}:
            raise ValueError("source generation is not exact 89 profile")
        added = [{k:r[k] for k in ("target_path","sha256","size_bytes")} for r in (exe,wrapper)]
        records = rows+added
        if len({r["target_path"].lower() for r in records})!=91:
            raise ValueError("duplicate or missing candidate member")
        final.mkdir()
        for row in rows:
            pig._copy_verified_file(staged/row["target_path"],final/row["target_path"],
                                    row["size_bytes"],row["sha256"])
        for row, data in ((exe,executable),(wrapper,wrapper_raw)):
            target = final/row["target_path"]
            target.parent.mkdir(parents=True,exist_ok=True)
            with target.open("xb") as f:
                f.write(data)
        manifest = payload.serialize(records)
        (final/ggm.MANIFEST).write_bytes(manifest)
        pig._verify_staging_root_exact(staged,rows,raw)
        pig._verify_staging_root_exact(final,records,manifest)
        if clean_sources(source_repo,commit)!=sources or launcher_bytes(launcher,launcher_sha)!=(exe,executable):
            raise ValueError("source changed during candidate preparation")
        pig._publish_no_replace(final,destination)
    return {"schema_version":1,"scope":"first_run_launcher_candidate_staging_only","commit":commit,
            "runtime_zip_sha256":zip_sha,"previous_candidate_manifest_sha256":original["registered_candidate_manifest_sha256"],
            "candidate_manifest_sha256":first.digest(manifest),"asset_count":91,"runtime_asset_count":85,
            "first_run_modules":original["first_run_modules"]+[wrapper],
            "launcher":exe,"launcher_source_inputs":[row for row,_ in sources],
            "loader_closure_verified":False,"installer_executed":False,"first_run_executed":False,
            "production_release_ready":False,"public_release_allowed":False}

def main() -> None:
    p=argparse.ArgumentParser(description=__doc__)
    for name in ("zip","runtime-repo","source-repo","launcher","destination"):
        p.add_argument("--"+name,type=Path,required=True)
    for name in ("zip-sha256","commit","launcher-sha256"):
        p.add_argument("--"+name,required=True)
    a=p.parse_args()
    print(json.dumps(prepare(a.zip,a.zip_sha256,a.commit,a.runtime_repo,a.source_repo,
                             a.launcher,a.launcher_sha256,a.destination),sort_keys=True))
if __name__=="__main__":
    main()
