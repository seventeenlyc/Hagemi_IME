#!/usr/bin/env python3
"""Hosted fixture: replace the legacy launcher in the exact 92 stage with the independently built curated variant."""
import json
import os
from pathlib import Path
import tempfile
import build_real_nsis_payload as payload
import generate_embedded_setup as embedded
import generate_generation_manifest as ggm
import installer_package_slice as ips
import prepare_installer_generation as pig
import prepare_first_run_launcher_payload as launcher
import prepare_curated_launcher_payload as curated
import verify_installer_license_payload as vilp

LAUNCHER = "x64/HagemiIME-FirstRun.exe"

def replace_launcher(records, info):
    embedded.verified_curated_profile(records)
    old = next(r for r in records if r["target_path"] == LAUNCHER)
    curated.require(info["sha256"] != old["sha256"], "Curated launcher must differ from legacy")
    result = [dict(r, size_bytes=info["size_bytes"], sha256=info["sha256"])
              if r["target_path"] == LAUNCHER else dict(r) for r in records]
    embedded.verified_curated_profile(result)
    return result

def main():
    e = os.environ
    curated.require(os.name == "nt" and e.get("GITHUB_ACTIONS") == "true" and
                    e.get("RUNNER_ENVIRONMENT") == "github-hosted" and
                    e.get("GITHUB_REPOSITORY") == "seventeenlyc/Hagemi_IME" and
                    (curated.NATIVE_BRANCH in (e.get("GITHUB_HEAD_REF"), e.get("GITHUB_REF_NAME")) or
                     curated.OWNER_BRANCH in (e.get("GITHUB_HEAD_REF"), e.get("GITHUB_REF_NAME")) or curated.owner_retention_dispatch(e)),
                    "Exact dedicated hosted branch required")
    temp = Path(e["RUNNER_TEMP"]).absolute()
    ips._safe_root(temp)
    evidence = temp / "hagemi-087-evidence"
    base = temp / "hagemi-101-curated-payload"
    out = temp / "hagemi-102-native-payload"
    source = temp / "hagemi-102-canonical"
    image = temp / "hagemi-102-launcher" / "Release" / launcher.LAUNCHER
    raw_report = vilp.read_stable(evidence, "curated-staging.json", 65536)
    report = json.loads(raw_report, object_pairs_hook=curated.unique)
    curated.require(report["scope"] == "hosted_curated_launcher_payload_staging_only" and
                    report["review_commit"] == e["GITHUB_SHA"] and
                    report["runtime_source_commit"] == curated.RUNTIME_COMMIT and
                    report["projection_sha256"] == curated.PROJECTION_SHA and
                    report["asset_count"] == 92 and report["unchanged_member_count"] == 90 and
                    all(report[k] is False for k in ("installer_created","installer_executed",
                                                    "first_run_executed","production_release_ready","public_release_allowed")),
                    "Curated stage provenance mismatch")
    old_raw, old_records = payload.read_manifest(base, report["candidate_manifest_sha256"])
    src = [record for record, _ in launcher.clean_sources(source, e["GITHUB_SHA"])]
    src.append(launcher.committed_input(source, e["GITHUB_SHA"],
               "src/installer_generation/curated_profile.hpp")[0])
    info, binary = launcher.launcher_bytes(image, e["CURATED_LAUNCHER_SHA256"])
    result = replace_launcher(old_records, info)
    new_raw = payload.serialize(result)
    with tempfile.TemporaryDirectory(prefix=".hagemi-102-", dir=temp) as directory:
        work = Path(directory) / "payload"
        work.mkdir()
        for r in result:
            rel = r["target_path"]
            dest = work / rel
            if rel == LAUNCHER:
                dest.parent.mkdir(parents=True, exist_ok=True)
                with dest.open("xb") as f:
                    f.write(binary)
            else:
                pig._copy_verified_file(base / rel, dest, r["size_bytes"], r["sha256"])
        with (work / ggm.MANIFEST).open("xb") as f:
            f.write(new_raw)
        pig._verify_staging_root_exact(base, old_records, old_raw)
        pig._verify_staging_root_exact(work, result, new_raw)
        pig._publish_no_replace(work, out)
    pig._verify_staging_root_exact(out, result, new_raw)
    report = dict(scope="hosted_curated_native_payload", review_commit=e["GITHUB_SHA"],
                  runtime_source_commit=curated.RUNTIME_COMMIT, projection_sha256=curated.PROJECTION_SHA,
                  base_staging_sha256=payload.digest(raw_report), base_manifest_sha256=payload.digest(old_raw),
                  manifest_sha256=payload.digest(new_raw), member_count=92, unchanged_from_92=91,
                  launcher=info, launcher_sources=src, installer_created=False,
                  production_release_ready=False, public_release_allowed=False)
    with (evidence / "native-generation.manifest").open("xb") as f:
        f.write(new_raw)
    with (evidence / "native-staging.json").open("x", encoding="utf-8", newline="\n") as f:
        json.dump(report, f, sort_keys=True, indent=2)
        f.write("\n")
    print(json.dumps(report, sort_keys=True))

if __name__ == "__main__":
    main()
