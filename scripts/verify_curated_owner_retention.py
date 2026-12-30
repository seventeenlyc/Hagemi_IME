"""Read-only same-run retention evidence verifier. Never invokes a release API."""
import json
import os
from pathlib import Path
import re
import build_real_nsis_payload as payload
import prepare_curated_launcher_payload as curated
import prepare_first_run_launcher_payload as launcher
import stage_curated_native_payload as native
import verify_installer_license_payload as vilp
import installer_package_slice as ips
from verify_native_msvc_runtime import dynamic_msvc_import

NAMES = ("generation.manifest", "staging.json", "curated-generation.manifest",
         "curated-staging.json", "reviewed-projection.json", "native-generation.manifest",
         "native-staging.json", "native-build.json", "native-closure.json")
TRUE = ("owner_gui_cancel_install", "installer_executed", "fresh_and_existing_profiles",
        "compiled_pack_present", "simultaneous_tip_service", "actual_deployer_recovery", "uninstalled")
FALSE = ("uac_prompt_verified", "binary_distributed", "physical_desktop_verified",
         "production_release_ready", "public_release_allowed")

def verify(raw, commit, setup_hash, probe_hash, info, sources):
    r = curated.require
    digest = payload.digest
    r(set(raw) == set(NAMES), "Exact evidence files required")
    def doc(name):
        return json.loads(raw[name], object_pairs_hook=curated.unique)
    a, b, n, build, closure = map(doc, ("staging.json", "curated-staging.json",
                                      "native-staging.json", "native-build.json", "native-closure.json"))
    a_raw, b_raw, n_raw = (raw[k] for k in ("generation.manifest", "curated-generation.manifest", "native-generation.manifest"))
    proj = curated.projection_from_bytes(raw["reviewed-projection.json"])
    a_rows = payload.parse(a_raw, a["candidate_manifest_sha256"])
    r(a["commit"] == curated.RUNTIME_COMMIT and a["runtime_zip_sha256"] == curated.RUNTIME_ZIP and a["asset_count"] == len(a_rows) == 91 and a["runtime_asset_count"] == 85 and
      a["scope"] == "first_run_launcher_candidate_staging_only" and
      all(a[k] is False for k in ("first_run_executed","installer_executed","production_release_ready","public_release_allowed")),
      "Historic runtime binding mismatch")
    r(payload.serialize(curated.plan(a_rows, proj)) == b_raw and
      b["baseline_manifest_sha256"] == digest(a_raw) and b["baseline_report_sha256"] == digest(raw["staging.json"]) and
      b["candidate_manifest_sha256"] == digest(b_raw) and
      b["review_commit"] == commit and b["runtime_source_commit"] == curated.RUNTIME_COMMIT and
      b["projection_sha256"] == curated.PROJECTION_SHA and b["asset_count"] == 92 and b["unchanged_member_count"] == 90 and
      b["scope"] == "hosted_curated_launcher_payload_staging_only" and b["data_count"] == 69 and
      b["runtime_zip_sha256"] == curated.RUNTIME_ZIP and b["projection_review_commit"] == curated.PROJECTION_REVIEW and
      all(b[k] is False for k in ("first_run_executed","installer_created","installer_executed","production_release_ready","public_release_allowed")),
      "Curated staged projection not bound")
    b_rows = payload.parse(b_raw, b["candidate_manifest_sha256"])
    r(payload.serialize(native.replace_launcher(b_rows, info)) == n_raw and
      n["scope"] == "hosted_curated_native_payload" and n["review_commit"] == commit and
      n["base_manifest_sha256"] == digest(b_raw) and n["base_staging_sha256"] == digest(raw["curated-staging.json"]) and
      n["runtime_source_commit"] == curated.RUNTIME_COMMIT and n["projection_sha256"] == curated.PROJECTION_SHA and
      n["member_count"] == 92 and n["unchanged_from_92"] == 91 and n["launcher"] == info and
      n["launcher_sources"] == sources and n["manifest_sha256"] == digest(n_raw),
      "Native stage binding mismatch")
    r(all(n[k] is False for k in ("installer_created", "production_release_ready", "public_release_allowed")),
      "Invalid native stage scope")
    r(all(re.fullmatch("[0-9a-f]{64}", v) for v in (commit, setup_hash, probe_hash, info["sha256"])) and
      build["setup_sha256"] == setup_hash and build["probe_sha256"] == probe_hash and
      build["launcher_sha256"] == info["sha256"] and build["manifest_sha256"] == digest(n_raw),
      "Exact tested binaries or generation mismatch")
    r(closure["scope"] == "hosted_curated_owner_trial_acceptance" and
      closure["review_commit"] == commit and closure["member_count"] == 92 and
      closure["manifest_sha256"] == digest(n_raw) and closure["setup_sha256"] == setup_hash and
      all(closure[k] is True for k in TRUE) and all(closure[k] is False for k in FALSE),
      "Incomplete or overclaimed actual acceptance")
    return digest(n_raw)

def main():
    e = os.environ
    curated.require(os.name == "nt" and e.get("GITHUB_ACTIONS") == "true" and
                    e.get("RUNNER_ENVIRONMENT") == "github-hosted" and curated.owner_retention_dispatch(e),
                    "Exact explicitly approved owner dispatch required")
    root = Path(e["RUNNER_TEMP"]).absolute()
    evidence = root / "hagemi-087-evidence"
    ips._safe_root(evidence)
    curated.require({p.name for p in evidence.iterdir()} == set(NAMES), "Unexpected evidence inventory")
    raw = {n: vilp.read_stable(evidence, n, 65536) for n in NAMES}
    commit = e["GITHUB_SHA"]
    source = root / "hagemi-102-canonical"
    sources = [record for record, _ in launcher.clean_sources(source, commit)]
    sources.append(launcher.committed_input(source, commit, "src/installer_generation/curated_profile.hpp")[0])
    build = json.loads(raw["native-build.json"], object_pairs_hook=curated.unique)
    image = root / "hagemi-102-launcher" / "Release" / launcher.LAUNCHER
    info, _ = launcher.launcher_bytes(image, build["launcher_sha256"])
    setup = root / "hagemi-103-bootstrap" / "Release"
    probe = root / "hagemi-087-probe" / "Release"
    setup_bytes = vilp.read_stable(setup, "HagemiIME-HostedBootstrap.exe", 128 * 1024 * 1024)
    info_pe = ips.parse_pe_bytes(setup_bytes)
    curated.require(info_pe["arch"] == "x64" and not any(dynamic_msvc_import(n) for n in info_pe["imports"] + info_pe["delay_imports"]),
                    "Owner bootstrap architecture or runtime mismatch")
    setup_hash = payload.digest(setup_bytes)
    probe_hash = payload.digest(vilp.read_stable(probe, "HagemiIME-FirstRun-Closure-Probe.exe", 32 * 1024 * 1024))
    exact = verify(raw, commit, setup_hash, probe_hash, info, sources)
    native_raw, _ = payload.read_manifest(root / "hagemi-102-native-payload", exact)
    curated.require(native_raw == raw["native-generation.manifest"], "Native tree changed after acceptance")
    print("Exact curated 92 owner same-run evidence and tested binary verified: " + exact)

if __name__ == "__main__":
    main()
