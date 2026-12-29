#!/usr/bin/env python3
"""Prepare an exact candidate payload; never execute scripts or an installer.

The hosted caller supplies an independently pinned preview digest and an exact
runtime commit. The four fixed first-run modules must originate from that same
checkout. The output is candidate staging only; no entry point, registration,
installation, source-closure or release-ready claim is made.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

import build_real_nsis_payload as payload
import generate_generation_manifest as ggm
import installer_package_slice as ips
import prepare_installer_generation as pig
import verify_installer_license_payload as vilp

MODULES = (
    "initialize_rime_defaults.ps1",
    "ensure_user_tip.ps1",
    "enable_user_tip_targeted.ps1",
    "user_tip_targeted_windows.ps1",
)
MODULE_MAX = 128 * 1024

def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()

def git_bytes(root: Path, *args: str) -> bytes:
    return subprocess.run(
        ["git", "-C", str(root), *args], check=True, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, timeout=20,
    ).stdout

def check_checkout(repo: Path, commit: str) -> None:
    if not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", commit):
        raise ValueError("exact revision required")
    ips._safe_root(repo)
    if git_bytes(repo, "rev-parse", "HEAD").strip().decode("ascii") != commit:
        raise ValueError("checkout does not match runtime commit")

def read_modules(repo: Path, commit: str) -> list[tuple[dict, bytes]]:
    check_checkout(repo, commit)
    result = []
    for name in MODULES:
        source = "scripts/" + name
        listing = git_bytes(repo, "ls-tree", "-z", commit, "--", source)
        match = re.fullmatch(
            rb"100644 blob ([0-9a-f]{40}|[0-9a-f]{64})\t" + re.escape(source.encode("ascii")) + rb"\x00",
            listing,
        )
        if not match or len(match[1]) != len(commit):
            raise ValueError("missing or non-regular committed first-run module: " + name)
        blob = match[1].decode("ascii")
        size_raw = git_bytes(repo, "cat-file", "-s", blob).strip()
        if not re.fullmatch(rb"[1-9][0-9]{0,5}", size_raw):
            raise ValueError("invalid first-run module size")
        size = int(size_raw)
        if size > MODULE_MAX:
            raise ValueError("oversized first-run module")
        committed = git_bytes(repo, "cat-file", "blob", blob)
        actual = vilp.read_stable(repo, source, size, size)
        if len(committed) != size or actual != committed:
            raise ValueError("working first-run module differs from pinned commit: " + name)
        result.append(({
            "source_path": source, "source_blob": blob,
            "target_path": "x64/first_run/" + name,
            "size_bytes": size, "sha256": digest(committed),
        }, committed))
    return result

def prepare_first_run_payload(zip_path: Path, zip_sha: str, commit: str, repo: Path,
                              destination: Path, *, module_repo: Path | None = None) -> dict:
    repo, zip_path, destination = repo.absolute(), zip_path.absolute(), destination.absolute()
    module_repo = (module_repo or repo).absolute()
    ips._safe_root(destination.parent)
    if destination.exists() or destination.is_symlink():
        raise ValueError("destination must not exist")
    for root in (repo, module_repo, zip_path):
        if destination == root or destination in root.parents or root in destination.parents:
            raise ValueError("separate source and output required")
    check_checkout(repo, commit)
    modules = read_modules(module_repo, commit)
    with tempfile.TemporaryDirectory(prefix=".hagemi-first-run-", dir=destination.parent) as temp:
        work = Path(temp)
        stage, final = work / "runtime", work / "candidate"
        report = pig.prepare_staging(zip_path=zip_path, expected_zip_sha256=zip_sha,
            commit=commit, repo_root=repo, staging_dir=stage, mode="preview-only")
        if (report.get("status") != "pass" or report.get("scope") != "preview_physical_staging_audit_only"
                or report.get("commit") != commit or report.get("input_zip_sha256") != zip_sha
                or report.get("asset_count") != 85 
                or report.get("production_release_ready") is not False):
            raise ValueError("runtime staging evidence mismatch")
        stage_sha = report.get("manifest_sha256")
        if not isinstance(stage_sha, str) or not re.fullmatch(r"[0-9a-f]{64}", stage_sha):
            raise ValueError("invalid staging manifest digest")
        raw, original = payload.read_manifest(stage, stage_sha)
        payload.check_payload_counts(original)
        registration = payload.registration_layout(original)
        records = registration + [{k: m[k] for k in ("target_path","sha256","size_bytes")}
                                  for m, _ in modules]
        if len(records) != 85 + len(MODULES):
            raise ValueError("candidate inventory mismatch")
        manifest = payload.serialize(records)
        final.mkdir()
        for row in original:
            source = row["target_path"]
            target = payload.RENAMES.get(source, source)
            pig._copy_verified_file(stage / source, final / target, row["size_bytes"], row["sha256"])
        for module, data in modules:
            dst = final / module["target_path"]
            dst.parent.mkdir(parents=True, exist_ok=True)
            with dst.open("xb") as f:
                f.write(data)
        with (final / ggm.MANIFEST).open("xb") as f:
            f.write(manifest)
        pig._verify_staging_root_exact(stage, original, raw)
        pig._verify_staging_root_exact(final, records, manifest)
        # Re-read pinned module bytes and revision at completion.
        check_checkout(repo, commit)
        if read_modules(module_repo, commit) != modules:
            raise ValueError("first-run input changed during preparation")
        pig._publish_no_replace(final, destination)
    return {
        "schema_version": 1, "scope": "first_run_candidate_staging_only",
        "commit": commit, "runtime_zip_sha256": zip_sha, "runtime_manifest_sha256": stage_sha,
        "registered_candidate_manifest_sha256": digest(manifest),
        "asset_count": len(records), "runtime_asset_count": 85,
        "first_run_modules": [m for m, _ in modules],
        "first_run_entry_installed": False, "installer_executed": False,
        "corresponding_source_verified": False, "production_release_ready": False,
        "public_release_allowed": False,
    }

def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--zip", type=Path, required=True)
    p.add_argument("--expected-zip-sha256", required=True)
    p.add_argument("--commit", required=True)
    p.add_argument("--repo-root", type=Path, required=True)
    p.add_argument("--module-repo-root", type=Path, required=True)
    p.add_argument("--destination", type=Path, required=True)
    args = p.parse_args()
    print(json.dumps(prepare_first_run_payload(args.zip, args.expected_zip_sha256,
          args.commit, args.repo_root, args.destination, module_repo=args.module_repo_root), sort_keys=True))

if __name__ == "__main__":
    main()
