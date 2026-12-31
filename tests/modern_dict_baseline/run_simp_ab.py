#!/usr/bin/env python3
"""Hosted-only real-librime A/B harness for the native simplified Chinese base candidate.

Compares:
- `--simp-base`: rime-pinyin-simp + rime-essay-simp + lotem/rime-octagram-data (zh-hans-t-essay-bgw.gram)
- `--simp-pack`: same base + independent curated modern increment pack `hagemi_modern_curated`

Fail-closed log verification enforces real loading of:
1. `essay-zh-hans` preset vocabulary
2. `zh-hans-t-essay-bgw.gram` via bundled `librime-octagram`
3. `hagemi_modern_curated` pack strictly matching the arm
4. Byte-identical `hagemi_pinyin_simp.table.bin` across both arms
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(REPO / "scripts"))
sys.path.insert(0, str(HERE))

import prepare_simplified_base as psb
from run_ab import FIXTURES, cases_bytes, compare, load_fixed_cases
from run_hosted import digest, inventory, plain, require

SCHEMA_ID = psb.SCHEMA_ID
PACK_NAME = psb.PACK_NAME
PACK_TABLE = PACK_NAME + ".table.bin"
MAIN_TABLE = SCHEMA_ID + ".table.bin"
GRAM_LANG = "zh-hans-t-essay-bgw"
GRAM_FILE = GRAM_LANG + ".gram"


def sha(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def verify_simp_log_evidence(raw: bytes, packed: bool) -> bytes:
    """Validate actual librime INFO/ERROR logs and return machine-readable lines."""
    require(len(raw) <= 32 * 1024 * 1024, "Simplified A/B diagnostics exceed bound")
    diagnostics = "\n".join(raw.decode("utf-8", errors="replace").splitlines())

    # 1. Confirm rime-essay-simp was actually loaded during compilation.
    require(
        re.search(r"loading preset vocabulary: essay-zh-hans[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
        "Missing actual essay-zh-hans preset vocabulary load evidence",
    )

    # 2. Confirm librime-octagram actually loaded zh-hans-t-essay-bgw.gram without fallback/error.
    require(
        re.search(r"use grammar: " + re.escape(GRAM_LANG) + r"[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
        "Missing actual octagram grammar selection evidence",
    )
    require(
        re.search(r"loading gram db: .*" + re.escape(GRAM_FILE) + r"[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
        "Missing actual gram db load path evidence",
    )
    require(
        re.search(r"found double array image of size [1-9][0-9]*\.[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
        "Missing nonempty octagram double-array image evidence",
    )
    for gram_err in (
        "failed to load grammar database: " + GRAM_LANG,
        "error opening gram db",
        "invalid metadata.",
        "double array image not found.",
    ):
        require(gram_err not in diagnostics, f"Octagram load reported error: {gram_err}")

    # 3. Confirm curated pack loading strictly matches the arm and compiled cleanly.
    pack_loaded = re.search(
        r"loaded pack: " + re.escape(PACK_NAME) + r"[^\S\r\n]*$", diagnostics, re.MULTILINE
    ) is not None
    require(pack_loaded == packed, "Curated pack load evidence contradicts arm")
    if packed:
        require(
            re.search(r"rebuilding pack '" + re.escape(PACK_NAME) + r"'[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
            "Fresh curated pack compilation evidence missing",
        )
        for err in ("failed to build pack: " + PACK_NAME, "dropping entry '", "invalid syllable in dictionary entry"):
            require(err not in diagnostics, f"Pack compile reported error: {err}")

    machine = [line for line in diagnostics.splitlines() if line.startswith(("CONTROL ", "METRIC ", "SUMMARY "))]
    return ("\n".join(machine) + "\n").encode("utf-8")


def parse_simp_report(raw: bytes, machine_logs: bytes, cases: list[dict[str, str]]) -> dict:
    require(len(raw) <= 256 * 1024 and len(machine_logs) <= 1024 * 1024, "Probe output exceeds bounds")
    require(raw.endswith(b"\n") and b"\r" not in raw, "Probe output is not LF TSV")
    fields = ["id", "category", "expected_word", "rank", "top1"]
    reader = csv.DictReader(io.StringIO(raw.decode("utf-8")), delimiter="\t", quoting=csv.QUOTE_NONE)
    require(reader.fieldnames == fields, "Probe TSV header mismatch")
    rows = list(reader)
    require(len(rows) == len(cases), "Incomplete simplified probe rows")
    summary: dict[str, dict[str, int]] = {}
    for row, case in zip(rows, cases):
        require(set(row) == set(fields) and all(row[k] is not None for k in fields), "Malformed result row")
        require(all(row[k] == case[k] for k in fields[:3]), "Case identity mismatch")
        require(re.fullmatch(r"[0-9]|10", row["rank"]) is not None and row["top1"], "Invalid rank or top1")
        rank = int(row["rank"])
        require((rank == 1) == (row["top1"] == row["expected_word"]), "Top-1 rank inconsistent")
        counts = summary.setdefault(row["category"], dict(total=0, top1=0, top10=0))
        counts["total"] += 1
        counts["top1"] += rank == 1
        counts["top10"] += rank > 0

    logs = machine_logs.decode("utf-8", errors="replace").splitlines()
    require(logs.count("CONTROL deploy_success=1 native_zh_hans=1 demotions_verified=12") == 1,
            "Missing native simplified Chinese or 12-case demotion positive control")
    metrics = [
        re.fullmatch(
            r"METRIC deploy_ms=(\d+) generated_bytes=(\d+) schema=" + re.escape(SCHEMA_ID) + r" cases=(\d+)",
            x,
        )
        for x in logs
        if x.startswith("METRIC ")
    ]
    require(len(metrics) == 1 and metrics[0] is not None, "Missing or invalid simplified metrics line")
    ms, size, count = map(int, metrics[0].groups())
    require(count == len(rows) and size > 0, "Invalid measured simplified deployment")

    declared: dict[str, dict[str, int]] = {}
    for line in logs:
        if not line.startswith("SUMMARY "):
            continue
        match = re.fullmatch(r"SUMMARY category=([a-z_]+) total=(\d+) top1=(\d+) top10=(\d+)", line)
        require(match is not None and match[1] not in declared, "Invalid summary line")
        declared[match[1]] = dict(zip(("total", "top1", "top10"), map(int, match.groups()[1:])))
    require(summary == declared, "Summary metrics inconsistent with TSV rows")
    return dict(deploy_ms=ms, generated_bytes=size, groups=summary)


def run_arm(
    temp: Path,
    upstream_dir: Path,
    curated_dir: Path,
    lock: dict,
    binary: Path,
    dll: Path,
    dll_hash: str,
    cases: list[dict[str, str]],
    packed: bool,
) -> tuple[list[dict[str, str]], dict, dict]:
    root = Path(tempfile.mkdtemp(prefix="hagemi-rime-simp-", dir=temp))
    shared = root / "shared"
    stage_report = psb.stage_simplified_candidate(
        upstream_dir,
        curated_dir,
        shared,
        lock,
        include_pack_in_schema=False,
        write_pack_file=packed,
    )
    shared_before = inventory(shared)
    raw_cases = cases_bytes(cases)
    (root / "cases.tsv").write_bytes(raw_cases)
    shutil.copyfile(binary, root / binary.name)
    shutil.copyfile(dll, root / "rime.dll")
    require(digest(root / "rime.dll") == dll_hash and digest(root / binary.name) == digest(binary),
            "Staged binary mismatch")

    result = subprocess.run(
        [str(root / binary.name), str(root), "--simp-pack" if packed else "--simp-base"],
        cwd=root,
        capture_output=True,
        timeout=300,
        check=False,
    )
    require(
        result.returncode == 0,
        "Actual simplified Rime probe failed: " + result.stderr[-4000:].decode("utf-8", errors="replace"),
    )
    machine_logs = verify_simp_log_evidence(result.stderr, packed)
    metrics = parse_simp_report(result.stdout, machine_logs, cases)

    build = root / "user" / "build"
    built = inventory(build)
    require(MAIN_TABLE in built and built[MAIN_TABLE][0] > 0, "Main simplified table missing")
    require((PACK_TABLE in built) == packed and (not packed or built[PACK_TABLE][0] > 0),
            "Curated pack table missing or unexpected")
    require(inventory(shared) == shared_before and digest(root / "cases.tsv") == sha(raw_cases)
            and digest(root / "rime.dll") == dll_hash, "Probe mutated fixture inputs")

    data = list(csv.DictReader(io.StringIO(result.stdout.decode("utf-8")), delimiter="\t"))
    arm_report = {
        "metrics": metrics,
        "main_table": built[MAIN_TABLE],
        "pack_table": built.get(PACK_TABLE),
        "pack_loaded": packed,
        "essay_zh_hans_loaded": True,
        "octagram_bgw_loaded": True,
    }
    return data, arm_report, stage_report


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream-dir", type=Path, required=True)
    parser.add_argument("--rime-dll", type=Path, required=True)
    parser.add_argument("--probe-exe", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    args = parser.parse_args()

    require(
        os.name == "nt"
        and os.environ.get("GITHUB_ACTIONS") == "true"
        and os.environ.get("HAGEMI_SIMP_BASELINE_HOSTED") == "1",
        "Hosted simplified A/B test only",
    )
    temp = Path(os.environ["RUNNER_TEMP"])
    plain(args.probe_exe)
    plain(args.rime_dll)
    dll_hash = digest(args.rime_dll)

    lock_report = psb.verify_lock_and_licenses(REPO)
    lock = psb.load_json_strict(psb.LOCK_PATH)
    psb.verify_staged_upstream_dir(args.upstream_dir, lock)

    curated_dir = REPO / "data" / "dicts" / "curated"
    curated_rows = psb.load_curated_entries(curated_dir)
    cases: list[dict[str, str]] = []
    for name, expected in FIXTURES.items():
        cases.extend(load_fixed_cases(HERE / name, expected))
    cases.extend(
        dict(id=f"cu_{i:03d}", category="curated", pinyin=p.replace(" ", ""), expected_word=w)
        for i, (w, p, _) in enumerate(curated_rows, start=1)
    )
    require(len(cases) == len({c["id"] for c in cases}) == 315, "Unexpected 315-case suite")

    before, base_report, base_stage = run_arm(
        temp, args.upstream_dir, curated_dir, lock, args.probe_exe, args.rime_dll, dll_hash, cases, False
    )
    after, pack_report, pack_stage = run_arm(
        temp, args.upstream_dir, curated_dir, lock, args.probe_exe, args.rime_dll, dll_hash, cases, True
    )
    require(base_report["main_table"] == pack_report["main_table"],
            "Simplified base table bytes changed across A/B arms")
    require(digest(args.rime_dll) == dll_hash, "Rime DLL mutated")

    skipped_set = set(pack_stage["skipped_words"])
    included_set = {w for w, _, _ in curated_rows if w not in skipped_set}
    candidate_pairs = {(w, p.replace(" ", "")) for w, p, _ in curated_rows}
    rows, groups, overlap_groups, regressions = compare(cases, before, after, included_set, candidate_pairs)

    report = {
        "scope": "hosted_simplified_base_ab_evidence",
        "git_commit": os.environ["GITHUB_SHA"],
        "lock_sha256": lock_report["lock_sha256"],
        "schema_id": SCHEMA_ID,
        "grammar_language": GRAM_LANG,
        "rime_dll_sha256": dll_hash,
        "combined_cases_sha256": sha(cases_bytes(cases)),
        "pack_source_sha256": pack_stage["pack_sha256"],
        "pack_source_bytes": pack_stage["pack_bytes"],
        "curated_total": pack_stage["curated_total"],
        "curated_included": pack_stage["curated_included"],
        "curated_exact_text_skipped": pack_stage["curated_exact_text_skipped"],
        "demotion_count": pack_stage["demotion_count"],
        "demotions_sha256": pack_stage["demotions_sha256"],
        "demotions_controls_verified": 12,
        "skipped_words": pack_stage["skipped_words"],
        "base_arm": base_report,
        "pack_arm": pack_report,
        "groups": groups,
        "fixed_suite_overlap": overlap_groups,
        "legacy_regressions": regressions,
        "production_ready": False,
        "caveat": "Candidate simplified base evaluation only; legacy 68/91/92 production locks and installer remain unchanged.",
    }

    out = args.evidence_dir
    require(not out.exists() and not out.is_symlink(), "Evidence destination already exists")
    out.mkdir(parents=False, exist_ok=False)
    with (out / "comparison.tsv").open("x", encoding="utf-8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]), delimiter="\t", lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    print(json.dumps(report, ensure_ascii=False))
    print("Actual hosted simplified base A/B evidence complete; NOT a production integration gate.")


if __name__ == "__main__":
    main()
