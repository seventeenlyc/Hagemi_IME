#!/usr/bin/env python3
"""Build a distinct 92-member curated installer input, not an installer."""
from __future__ import annotations

import json
import os
import re
from pathlib import Path
import tempfile

import build_real_nsis_payload as payload
import generate_embedded_setup as embedded
import generate_generation_manifest as ggm
import installer_package_slice as ips
import prepare_installer_generation as pig
import project_modern_dictionary as modern
import verify_installer_license_payload as vilp

ROOT = Path(__file__).resolve().parents[1]
RUNTIME_COMMIT = "b7e5eeaae721dbf85fc045feedec6fe3d499d24a18d538d3c87ed52585252f90"
RUNTIME_ZIP = "7ee9c19e06bb908fcbe190eebe9a9f8de38a4ba1fdff9c25a19e01723d84fe58"
PROJECTION_REVIEW = "8be047c68738ac2f3e041c2c4dc9b28fa77303f3052af9f21051e618246248b9"
PROJECTION_SHA = "a87428bf8f07c231f06a1be3536d82866bf518766837271e36efbf959da6351e"
ORIGINAL_SCHEMA = (2809, "668b4d4957e4cc8f9cea32ed3f08f0ecf4a7be8cdba058700507487bd96dd5c7")
NEW_SCHEMA = (2842, "bffe5927ffe6eb295ada3833c6bea74136c5f2ce8428a1d655658f69fc9ee2f0")
NEW_PACK = (7066, "e5963640d819465237f63344caff1a9c56435ccb39bd45cdcb1d366624452f72")
SCHEMA = "x64/data/" + modern.SCHEMA
PACK = "x64/data/" + modern.SOURCE
BRANCH = "ai/HAGEMI-IME-101-CURATED-LAUNCHER-PAYLOAD"
NATIVE_BRANCH = "ai/HAGEMI-IME-102-CURATED-NATIVE-CLOSURE"
OWNER_BRANCH = "ai/HAGEMI-IME-103-CURATED-OWNER-TRIAL"


def owner_retention_dispatch(env):
    """Main-only, exact owner-requested retention; never a generic branch bypass."""
    return (env.get("GITHUB_EVENT_NAME") == "workflow_dispatch" and
            env.get("GITHUB_REF") == "refs/heads/main" and
            env.get("GITHUB_WORKFLOW_REF") == "seventeenlyc/Hagemi_IME/.github/workflows/retain_curated_owner_trial.yml@refs/heads/main" and
            env.get("GITHUB_REPOSITORY") == "seventeenlyc/Hagemi_IME" and
            env.get("GITHUB_ACTOR") == env.get("GITHUB_TRIGGERING_ACTOR") == "seventeenlyc" and
            env.get("GITHUB_ACTOR_ID") == "233707199" and
            env.get("OWNER_PRIVATE_DRAFT") == "true" and
            bool(re.fullmatch(r"[0-9a-f]{64}", env.get("GITHUB_SHA", ""))) and
            env.get("OWNER_EXPECTED_MAIN") == env.get("GITHUB_SHA"))


def require(ok, why):
    if not ok:
        raise ValueError(why)


def unique(items):
    out = {}
    for key, value in items:
        require(key not in out, "Duplicate JSON field")
        out[key] = value
    return out


def projection_from_bytes(raw: bytes) -> dict:
    require(payload.digest(raw) == PROJECTION_SHA, "Reviewed projection digest mismatch")
    d = json.loads(raw.decode("utf-8"), object_pairs_hook=unique)
    require(d["scope"] == "hosted_curated_data_projection" and
            [d[k] for k in ("baseline_count", "projected_count", "curated_count", "included_count", "exact_text_excluded")]
            == [68, 69, 225, 211, 14] and d["prior_experiment_pack_sha256"] == modern.HISTORICAL_PACK_SHA and
            d["original_schema_sha256"] == ORIGINAL_SCHEMA[1] and d["projected_schema_sha256"] == NEW_SCHEMA[1] and
            d["pack_sha256"] == NEW_PACK[1] and
            all(d[k] is False for k in ("production_ready", "license_payload_verified", "installer_created")),
            "Reviewed projection contract changed")
    return d


def row(path, size, digest):
    return dict(target_path=path, size_bytes=size, sha256=digest)


def plan(records: list[dict], projected: dict) -> list[dict]:
    # Retain the existing 91-member shape contract without weakening it.
    embedded.verified_profile(records, False, launcher_candidate=True)
    payload.serialize(records)
    old = {r["target_path"]: (r["size_bytes"], r["sha256"]) for r in records}
    old_data = {k: v for k, v in old.items() if k.startswith("x64/data/")}
    require(len(old_data) == 68 and old_data.get(SCHEMA) == ORIGINAL_SCHEMA and PACK not in old,
            "Unexpected old static data")
    data = {}
    for item in projected["assets"]:
        require(set(item) == {"source", "size", "sha256"} and
                isinstance(item["source"], str) and item["source"].startswith("data/") and
                type(item["size"]) is int, "Invalid projection row")
        path = "x64/" + item["source"]
        require(path not in data, "Duplicate projection path")
        data[path] = (item["size"], item["sha256"])
    require(len(data) == 69 and set(data) == set(old_data) | {PACK} and
            data[SCHEMA] == NEW_SCHEMA and data[PACK] == NEW_PACK and
            all(data[k] == v for k, v in old_data.items() if k != SCHEMA),
            "Projection differs from authenticated baseline")
    result = [row(k, *(data[k] if k == SCHEMA else v)) for k, v in old.items()]
    result.append(row(PACK, *data[PACK]))
    require(len(result) == 92, "Candidate count mismatch")
    payload.serialize(result)
    # The other 90 declared inputs (including both DLLs, launcher, five
    # first-run scripts and six notices) are byte-identical, not repackaged
    # from an unverified path.
    require({r["target_path"]: (r["size_bytes"], r["sha256"]) for r in result
             if r["target_path"] not in {SCHEMA, PACK}} ==
            {k: v for k, v in old.items() if k != SCHEMA}, "Non-dictionary payload changed")
    return result


def stage() -> dict:
    require(os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("RUNNER_ENVIRONMENT") == "github-hosted" and
            os.environ.get("GITHUB_REPOSITORY") == "seventeenlyc/Hagemi_IME" and
            (os.environ.get("GITHUB_HEAD_REF") in {BRANCH, NATIVE_BRANCH, OWNER_BRANCH} or os.environ.get("GITHUB_REF_NAME") in {BRANCH, NATIVE_BRANCH, OWNER_BRANCH} or owner_retention_dispatch(os.environ)),
            "Exact hosted candidate branch required")
    temp = Path(os.environ["RUNNER_TEMP"]).absolute()
    ips._safe_root(temp)
    evidence = temp / "hagemi-087-evidence"
    baseline = temp / "hagemi-087-payload"
    projection_root = temp / "hagemi-101-projection"
    destination = temp / "hagemi-101-curated-payload"
    ips._safe_root(evidence)
    ips._safe_root(projection_root)
    require(not destination.exists() and not destination.is_symlink(), "Candidate target exists")
    source_report_raw = vilp.read_stable(evidence, "staging.json", 65536)
    source_report = json.loads(source_report_raw.decode("utf-8"), object_pairs_hook=unique)
    require(source_report["scope"] == "first_run_launcher_candidate_staging_only" and
            source_report["commit"] == RUNTIME_COMMIT and source_report["runtime_zip_sha256"] == RUNTIME_ZIP and
            type(source_report["asset_count"]) is int and source_report["asset_count"] == 91 and
            source_report["runtime_asset_count"] == 85 and
            all(source_report[k] is False for k in ("production_release_ready", "public_release_allowed",
                                                   "installer_executed", "first_run_executed")),
            "Legacy launcher candidate report mismatch")
    manifest, original = payload.read_manifest(baseline, source_report["candidate_manifest_sha256"])
    old = {r["target_path"]: (r["size_bytes"], r["sha256"]) for r in original}
    projection_raw = vilp.read_stable(projection_root, "projection.json", 65536)
    projection = projection_from_bytes(projection_raw)
    new_records = plan(original, projection)

    rows = []
    for name, (digest, count) in modern.CURATED.items():
        path = ROOT / "data/dicts/curated" / name
        raw = modern.bounded_read(path, modern.plain_file_stat(path).st_size, digest)
        rows.extend(modern.parse_curated(raw, count, digest))
    def read_old(name):
        rel = "x64/data/" + name
        return modern.bounded_read(baseline / rel, *old[rel])
    schema = modern.project_schema(read_old(modern.SCHEMA))
    pack = modern.build_pack(rows, modern.existing_words(read_old("luna_pinyin.dict.yaml"), read_old("essay.txt")))
    require((len(schema), payload.digest(schema)) == NEW_SCHEMA and
            (len(pack), payload.digest(pack)) == NEW_PACK, "Candidate rebuild not equal to reviewed bytes")

    new_manifest = payload.serialize(new_records)
    with tempfile.TemporaryDirectory(prefix=".hagemi-101-", dir=temp) as temporary:
        work = Path(temporary) / "payload"
        work.mkdir()
        for r in new_records:
            rel = r["target_path"]
            target = work / rel
            if rel in (SCHEMA, PACK):
                target.parent.mkdir(parents=True, exist_ok=True)
                with target.open("xb") as out:
                    out.write(schema if rel == SCHEMA else pack)
            else:
                pig._copy_verified_file(baseline / rel, target, r["size_bytes"], r["sha256"])
        with (work / ggm.MANIFEST).open("xb") as out:
            out.write(new_manifest)
        pig._verify_staging_root_exact(baseline, original, manifest)
        pig._verify_staging_root_exact(work, new_records, new_manifest)
        pig._publish_no_replace(work, destination)
    pig._verify_staging_root_exact(destination, new_records, new_manifest)
    report = dict(scope="hosted_curated_launcher_payload_staging_only", review_commit=os.environ["GITHUB_SHA"],
                  runtime_source_commit=RUNTIME_COMMIT, runtime_zip_sha256=RUNTIME_ZIP,
                  projection_review_commit=PROJECTION_REVIEW, projection_sha256=PROJECTION_SHA,
                  baseline_report_sha256=payload.digest(source_report_raw),
                  baseline_manifest_sha256=payload.digest(manifest), candidate_manifest_sha256=payload.digest(new_manifest),
                  asset_count=92, runtime_asset_count=86, data_count=69, unchanged_member_count=90,
                  old_schema_sha256=ORIGINAL_SCHEMA[1], schema_sha256=NEW_SCHEMA[1], pack_sha256=NEW_PACK[1],
                  installer_created=False, installer_executed=False, first_run_executed=False,
                  production_release_ready=False, public_release_allowed=False)
    for name, data in (("curated-generation.manifest", new_manifest), ("reviewed-projection.json", projection_raw),
                       ("curated-staging.json", (json.dumps(report, sort_keys=True, indent=2) + "\n").encode("utf-8"))):
        with (evidence / name).open("xb") as out:
            out.write(data)
    return report


if __name__ == "__main__":
    print(json.dumps(stage(), sort_keys=True))
