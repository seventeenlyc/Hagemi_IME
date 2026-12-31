#!/usr/bin/env python3
"""Hosted-only 4-arm real-librime A/B evaluation harness for smart typo correction.

Evaluates the full product stack (hagemi_pinyin_simp + essay-zh-hans + octagram
zh-hans-t-essay-bgw.gram + hagemi_modern_curated + hagemi_english) across 4 arms:
  1. baseline           : current schema without enable_correction / extra transpositions / fuzzy
  2. smart              : zero-collision transpositions + translator/enable_correction: true
  3. smart_fuzzy        : smart + fuzz/ common fuzzy pinyin (retroflex + clean nasals)
  4. smart_fuzzy_strict : smart_fuzzy + translator/strict_spelling: true (phrase-only fuzzy)

Also verifies via an isolated subprocess (`--custom-fuzzy-check`) that end users on the
default `smart` arm can opt into common fuzzy pinyin with a single `__include:` line in
`hagemi_pinyin_simp.custom.yaml`.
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
from typing import Any

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(REPO / "scripts"))
sys.path.insert(0, str(HERE))

import prepare_english_dict as ped
import prepare_simplified_base as psb
from run_ab import FIXTURES, cases_bytes, load_fixed_cases
from run_hosted import digest, inventory, plain, require

ARMS = psb.CORRECTION_PROFILES
SCHEMA_ID = psb.SCHEMA_ID
MAIN_TABLE = SCHEMA_ID + ".table.bin"
MAIN_PRISM = SCHEMA_ID + ".prism.bin"
PACK_NAME = psb.PACK_NAME
PACK_TABLE = PACK_NAME + ".table.bin"
EN_TABLE = ped.DICT_NAME + ".table.bin"
EN_PRISM = ped.DICT_NAME + ".prism.bin"
GRAM_LANG = "zh-hans-t-essay-bgw"
GRAM_FILE = GRAM_LANG + ".gram"
TYPO_CASES_PATH = HERE / "typo_cases.tsv"

TYPO_CATEGORY_COUNTS: dict[str, int] = {
    "adjacent_key": 20,
    "transposition": 15,
    "omit_extra": 10,
    "fuzzy_pinyin": 15,
    "clean_guard": 10,
    "english_guard": 10,
}
ALL_CATEGORY_ORDER: tuple[str, ...] = (
    "common_legacy",
    "tech_modern",
    "polyphone",
    "curated",
    "adjacent_key",
    "transposition",
    "omit_extra",
    "fuzzy_pinyin",
    "clean_guard",
    "english_guard",
)
BASELINE_CLEAN_CATEGORIES = frozenset({"common_legacy", "tech_modern", "polyphone", "curated"})
RESULT_FIELDS = ["id", "category", "pinyin", "expected_word", "rank", "top1", "top3", "latency_us"]


def sha(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def load_typo_cases(path: Path = TYPO_CASES_PATH) -> tuple[list[dict[str, str]], str]:
    plain(path)
    raw = path.read_bytes()
    require(0 < len(raw) <= 256 * 1024, "typo_cases.tsv size out of bounds")
    require(raw.endswith(b"\n") and b"\r" not in raw and not raw.startswith(b"\xef\xbb\xbf"),
            "typo_cases.tsv must be UTF-8 LF without BOM")
    rd = csv.DictReader(io.StringIO(raw.decode("utf-8", errors="strict")), delimiter="\t", quoting=csv.QUOTE_NONE)
    require(rd.fieldnames == ["id", "category", "pinyin", "expected_word"], "typo_cases.tsv header mismatch")
    rows = list(rd)
    seen_ids: set[str] = set()
    counts: dict[str, int] = {}
    for row in rows:
        require(all(row[k] is not None and row[k] != "" for k in ("id", "category", "pinyin", "expected_word")),
                f"malformed typo case row: {row!r}")
        cid = row["id"]
        cat = row["category"]
        code = row["pinyin"]
        require(re.fullmatch(r"[a-z0-9_]+", cid) is not None and cid not in seen_ids, f"invalid or dup id: {cid!r}")
        require(cat in TYPO_CATEGORY_COUNTS, f"unexpected typo category: {cat!r}")
        require(re.fullmatch(r"[a-z]{1,64}", code) is not None, f"invalid input code: {code!r}")
        seen_ids.add(cid)
        counts[cat] = counts.get(cat, 0) + 1
    require(counts == TYPO_CATEGORY_COUNTS, f"typo_cases.tsv category quota mismatch: {counts}")
    return rows, sha(raw)


def verify_correction_log_evidence(raw: bytes, arm: str) -> bytes:
    """Validate real librime INFO/ERROR logs for full product stack."""
    require(arm in ARMS, f"unsupported arm: {arm!r}")
    require(len(raw) <= 32 * 1024 * 1024, "Correction A/B diagnostics exceed bound")
    diagnostics = "\n".join(raw.decode("utf-8", errors="replace").splitlines())

    require(
        re.search(r"loading preset vocabulary: essay-zh-hans[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
        "Missing actual essay-zh-hans preset vocabulary load evidence",
    )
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
    require(
        re.search(r"loaded pack: " + re.escape(PACK_NAME) + r"[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None,
        "Missing hagemi_modern_curated pack load evidence",
    )
    require(
        re.search(r"hagemi_english", diagnostics) is not None,
        "Missing hagemi_english dictionary compilation/load evidence",
    )
    for err in (
        "failed to load grammar database: " + GRAM_LANG,
        "error opening gram db",
        "invalid metadata.",
        "double array image not found.",
        "failed to build pack: " + PACK_NAME,
        "dropping entry '",
        "invalid syllable in dictionary entry",
    ):
        require(err not in diagnostics, f"librime reported fatal error: {err}")

    machine = [line for line in diagnostics.splitlines() if line.startswith(("CONTROL ", "METRIC ", "SUMMARY "))]
    return ("\n".join(machine) + "\n").encode("utf-8")


def parse_correction_report(
    raw_stdout: bytes,
    machine_logs: bytes,
    cases: list[dict[str, str]],
    arm: str,
) -> tuple[list[dict[str, str]], dict[str, Any]]:
    require(arm in ARMS, f"unsupported arm: {arm!r}")
    require(len(raw_stdout) <= 512 * 1024 and len(machine_logs) <= 1024 * 1024, "Probe output exceeds bounds")
    require(raw_stdout.endswith(b"\n") and b"\r" not in raw_stdout, "Probe stdout is not LF TSV")

    reader = csv.DictReader(io.StringIO(raw_stdout.decode("utf-8")), delimiter="\t", quoting=csv.QUOTE_NONE)
    require(reader.fieldnames == RESULT_FIELDS, "Correction probe TSV header mismatch")
    rows = list(reader)
    require(len(rows) == len(cases), f"Incomplete correction probe rows: {len(rows)} != {len(cases)}")

    summary: dict[str, dict[str, int]] = {}
    for row, case in zip(rows, cases):
        require(set(row) == set(RESULT_FIELDS) and all(row[k] is not None for k in RESULT_FIELDS), "Malformed row")
        require(all(row[k] == case[k] for k in ("id", "category", "pinyin", "expected_word")), "Case identity mismatch")
        require(re.fullmatch(r"[0-9]|10", row["rank"]) is not None, f"Invalid rank: {row['rank']!r}")
        require(re.fullmatch(r"[0-9]+", row["latency_us"]) is not None, f"Invalid latency_us: {row['latency_us']!r}")
        require(row["top1"] != "" and row["top3"] != "", "Missing top1/top3 token")
        rank = int(row["rank"])
        is_empty = row["top1"] == "<empty>"
        if is_empty:
            require(rank == 0 and row["top3"] == "<empty>", "Empty menu row must have rank=0")
        else:
            require((rank == 1) == (row["top1"] == row["expected_word"]), "Top-1 rank inconsistent with top1 text")

        counts = summary.setdefault(row["category"], {"total": 0, "top1": 0, "top10": 0, "empty": 0})
        counts["total"] += 1
        counts["top1"] += int(rank == 1)
        counts["top10"] += int(rank > 0)
        counts["empty"] += int(is_empty)

    logs = machine_logs.decode("utf-8", errors="replace").splitlines()
    expected_ctrl = f"CONTROL deploy_success=1 native_zh_hans=1 arm={arm}"
    require(logs.count(expected_ctrl) == 1, f"Missing positive control line: {expected_ctrl}")

    metric_rx = re.compile(
        r"METRIC deploy_ms=(\d+) table_bytes=(\d+) prism_bytes=(\d+) generated_bytes=(\d+) "
        r"p50_us=(\d+) p95_us=(\d+) p99_us=(\d+) schema="
        + re.escape(SCHEMA_ID)
        + r" arm="
        + re.escape(arm)
        + r" cases=(\d+)"
    )
    metrics = [metric_rx.fullmatch(line) for line in logs if line.startswith("METRIC ")]
    require(len(metrics) == 1 and metrics[0] is not None, "Missing or malformed METRIC line")
    deploy_ms, table_bytes, prism_bytes, gen_bytes, p50_us, p95_us, p99_us, count = map(int, metrics[0].groups())
    require(count == len(rows) and table_bytes > 0 and prism_bytes > 0 and gen_bytes > 0, "Invalid metric values")

    declared: dict[str, dict[str, int]] = {}
    for line in logs:
        if not line.startswith("SUMMARY "):
            continue
        m = re.fullmatch(r"SUMMARY category=([a-z_]+) total=(\d+) top1=(\d+) top10=(\d+) empty=(\d+)", line)
        require(m is not None and m[1] not in declared, f"Malformed or duplicate SUMMARY line: {line!r}")
        declared[m[1]] = dict(zip(("total", "top1", "top10", "empty"), map(int, m.groups()[1:])))
    require(summary == declared, "SUMMARY counts disagree with TSV rows")

    return rows, {
        "deploy_ms": deploy_ms,
        "table_bytes": table_bytes,
        "prism_bytes": prism_bytes,
        "generated_bytes": gen_bytes,
        "p50_us": p50_us,
        "p95_us": p95_us,
        "p99_us": p99_us,
        "groups": summary,
    }


def parse_custom_fuzzy_check(raw_stdout: bytes, raw_stderr: bytes) -> dict[str, Any]:
    require(raw_stdout.endswith(b"\n") and b"\r" not in raw_stdout, "Custom fuzzy check output not LF")
    diag = raw_stderr.decode("utf-8", errors="replace")
    m = re.search(r"CONTROL custom_fuzzy_include=1 zenjin_rank=(\d+) jaixin_rank=(\d+)\b", diag)
    require(m is not None, "Missing custom_fuzzy_include control line")
    rd = csv.DictReader(io.StringIO(raw_stdout.decode("utf-8")), delimiter="\t", quoting=csv.QUOTE_NONE)
    rows = list(rd)
    require(len(rows) == 1 and rows[0]["custom_fuzzy_include"] == "1", "Invalid custom fuzzy check row")
    z_rank = int(rows[0]["zenjin_rank"])
    j_rank = int(rows[0]["jaixin_rank"])
    require(z_rank == int(m[1]) and j_rank == int(m[2]) and 1 <= z_rank <= 10, "Custom fuzzy check mismatch")
    return {
        "verified": True,
        "zenjin_rank": z_rank,
        "zenjin_top1": rows[0]["zenjin_top1"],
        "jaixin_rank": j_rank,
        "jaixin_top1": rows[0]["jaixin_top1"],
    }


def build_comparison(
    cases: list[dict[str, str]],
    arm_rows: dict[str, list[dict[str, str]]],
) -> tuple[list[dict[str, Any]], dict[str, dict[str, Any]]]:
    """Build per-case multi-arm table and regression/gain analysis vs baseline."""
    require("baseline" in arm_rows, "baseline arm required for comparison")
    base_by_id = {r["id"]: r for r in arm_rows["baseline"]}
    table: list[dict[str, Any]] = []
    for case in cases:
        cid = case["id"]
        entry: dict[str, Any] = {
            "id": cid,
            "category": case["category"],
            "pinyin": case["pinyin"],
            "expected_word": case["expected_word"],
        }
        for arm in ARMS:
            row = next(r for r in arm_rows[arm] if r["id"] == cid)
            entry[f"{arm}_rank"] = int(row["rank"])
            entry[f"{arm}_top1"] = row["top1"]
            entry[f"{arm}_top3"] = row["top3"]
        table.append(entry)

    deltas: dict[str, dict[str, Any]] = {}
    for arm in ARMS:
        if arm == "baseline":
            continue
        clean_315_top1_reg: list[dict[str, Any]] = []
        clean_315_top1_gain: list[dict[str, Any]] = []
        english_reg: list[dict[str, Any]] = []
        clean_guard_reg: list[dict[str, Any]] = []
        typo_top1_gain: list[dict[str, Any]] = []
        typo_top10_gain: list[dict[str, Any]] = []

        for row in arm_rows[arm]:
            cid = row["id"]
            b = base_by_id[cid]
            b_rank, a_rank = int(b["rank"]), int(row["rank"])
            cat = row["category"]
            item = {
                "id": cid,
                "category": cat,
                "pinyin": row["pinyin"],
                "expected_word": row["expected_word"],
                "baseline_rank": b_rank,
                "baseline_top1": b["top1"],
                "arm_rank": a_rank,
                "arm_top1": row["top1"],
                "arm_top3": row["top3"],
            }
            if cat in BASELINE_CLEAN_CATEGORIES:
                if b_rank == 1 and a_rank != 1:
                    clean_315_top1_reg.append(item)
                elif b_rank != 1 and a_rank == 1:
                    clean_315_top1_gain.append(item)
            elif cat == "english_guard":
                if (b_rank == 1 and a_rank != 1) or (b_rank > 0 and (a_rank == 0 or a_rank > b_rank)):
                    english_reg.append(item)
            elif cat == "clean_guard":
                if (b_rank == 1 and a_rank != 1) or (b_rank > 0 and a_rank == 0):
                    clean_guard_reg.append(item)
            else:
                if b_rank != 1 and a_rank == 1:
                    typo_top1_gain.append(item)
                if b_rank == 0 and a_rank > 0:
                    typo_top10_gain.append(item)

        deltas[arm] = {
            "clean_315_top1_regressions": clean_315_top1_reg,
            "clean_315_top1_gains": clean_315_top1_gain,
            "english_guard_regressions": english_reg,
            "clean_guard_regressions": clean_guard_reg,
            "typo_top1_gains_count": len(typo_top1_gain),
            "typo_top10_gains_count": len(typo_top10_gain),
        }
    return table, deltas


def render_summary_markdown(report: dict[str, Any]) -> str:
    lines: list[str] = [
        "# Hagemi IME Smart Correction 4-Arm Real-`librime` A/B Report",
        "",
        f"- Commit: `{report['git_commit']}`",
        f"- Schema: `{report['schema_id']}` + `{PACK_NAME}` + `hagemi_english` + `{GRAM_LANG}`",
        f"- Custom user `__include: hagemi_fuzzy_pinyin:/patch_common_fuzzy` verified: "
        f"`{report['custom_fuzzy_include']['verified']}` "
        f"(zenjin→震惊 rank={report['custom_fuzzy_include']['zenjin_rank']}, "
        f"top1=`{report['custom_fuzzy_include']['zenjin_top1']}`; "
        f"jaixin→开心 rank={report['custom_fuzzy_include']['jaixin_rank']})",
        "",
        "## 1. Performance & Footprint",
        "",
        "| Arm | Deploy (ms) | `prism.bin` (B) | `table.bin` (B) | P50 (us) | P95 (us) | P99 (us) |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for arm in ARMS:
        m = report["arms"][arm]["metrics"]
        lines.append(
            f"| `{arm}` | {m['deploy_ms']} | {m['prism_bytes']} | {m['table_bytes']} | "
            f"{m['p50_us']} | {m['p95_us']} | {m['p99_us']} |"
        )

    lines.extend([
        "",
        "## 2. Category Accuracy (Top-1 / Top-10)",
        "",
        "| Category | Total | `baseline` | `smart` | `smart_fuzzy` | `smart_fuzzy_strict` |",
        "| --- | ---: | --- | --- | --- | --- |",
    ])
    for cat in ALL_CATEGORY_ORDER:
        tot = report["arms"]["baseline"]["metrics"]["groups"][cat]["total"]
        cells = []
        for arm in ARMS:
            g = report["arms"][arm]["metrics"]["groups"][cat]
            cells.append(f"{g['top1']}/{g['top10']}")
        lines.append(f"| `{cat}` | {tot} | " + " | ".join(cells) + " |")

    lines.extend([
        "",
        "## 3. Regression Summary vs `baseline`",
        "",
        "| Arm | 315 Clean Top-1 Regressions | English Guard Regressions | Clean Guard Regressions | Typo Top-1 Gains | Typo Top-10 Gains |",
        "| --- | ---: | ---: | ---: | ---: | ---: |",
    ])
    for arm in ARMS:
        if arm == "baseline":
            continue
        d = report["deltas_vs_baseline"][arm]
        lines.append(
            f"| `{arm}` | {len(d['clean_315_top1_regressions'])} | {len(d['english_guard_regressions'])} | "
            f"{len(d['clean_guard_regressions'])} | +{d['typo_top1_gains_count']} | +{d['typo_top10_gains_count']} |"
        )

    lines.extend([
        "",
        "## 4. Spotlight Cases (`jaixin`, `zenjin`, Guard Controls)",
        "",
        "| Input | Expected | `baseline` | `smart` | `smart_fuzzy` | `smart_fuzzy_strict` |",
        "| --- | --- | --- | --- | --- | --- |",
    ])
    spot_ids = ("aj_01", "aj_02", "aj_03", "tr_01", "tr_02", "tr_10", "oe_01", "fz_01", "fz_02", "cg_08", "cg_09", "eg_01", "eg_03")
    by_id = {row["id"]: row for row in report["spotlight_rows"]}
    for sid in spot_ids:
        if sid not in by_id:
            continue
        r = by_id[sid]
        vals = [f"r{r[f'{arm}_rank']} ({r[f'{arm}_top1']})" for arm in ARMS]
        lines.append(f"| `{r['pinyin']}` | {r['expected_word']} | " + " | ".join(vals) + " |")

    lines.append("")
    return "\n".join(lines)


def run_arm(
    temp: Path,
    upstream_dir: Path,
    curated_dir: Path,
    english_dir: Path,
    lock: dict[str, Any],
    binary: Path,
    dll: Path,
    dll_hash: str,
    cases: list[dict[str, str]],
    arm: str,
) -> tuple[list[dict[str, str]], dict[str, Any], Path]:
    root = Path(tempfile.mkdtemp(prefix="hagemi-rime-corr-", dir=temp))
    shared = root / "shared"
    stage_report = psb.stage_simplified_candidate(
        upstream_dir,
        curated_dir,
        shared,
        lock,
        include_pack_in_schema=True,
        include_english=True,
        write_pack_file=True,
        correction_profile=arm,
        write_fuzzy_preset=True if arm != "baseline" else False,
    )
    for fname in ("hagemi_english.dict.yaml", "hagemi_english.schema.yaml"):
        shutil.copyfile(english_dir / fname, shared / fname)

    shared_before = inventory(shared)
    raw_cases = cases_bytes(cases)
    (root / "cases.tsv").write_bytes(raw_cases)
    shutil.copyfile(binary, root / binary.name)
    shutil.copyfile(dll, root / "rime.dll")
    require(digest(root / "rime.dll") == dll_hash and digest(root / binary.name) == digest(binary),
            "Staged binary mismatch")

    result = subprocess.run(
        [str(root / binary.name), str(root), "--arm", arm],
        cwd=root,
        capture_output=True,
        timeout=300,
        check=False,
    )
    require(
        result.returncode == 0,
        f"Correction probe arm={arm} failed: " + result.stderr[-4000:].decode("utf-8", errors="replace"),
    )
    machine_logs = verify_correction_log_evidence(result.stderr, arm)
    rows, metrics = parse_correction_report(result.stdout, machine_logs, cases, arm)

    build = root / "user" / "build"
    built = inventory(build)
    for req_bin in (MAIN_TABLE, MAIN_PRISM, PACK_TABLE, EN_TABLE, EN_PRISM):
        require(req_bin in built and built[req_bin][0] > 0, f"Missing built binary {req_bin} in arm={arm}")
    require(inventory(shared) == shared_before and digest(root / "cases.tsv") == sha(raw_cases)
            and digest(root / "rime.dll") == dll_hash, f"Probe mutated fixture inputs in arm={arm}")

    arm_report = {
        "arm": arm,
        "schema_sha256": stage_report["schema_sha256"],
        "fuzzy_preset_written": stage_report["fuzzy_preset_written"],
        "metrics": metrics,
        "main_table": built[MAIN_TABLE],
        "main_prism": built[MAIN_PRISM],
        "pack_table": built[PACK_TABLE],
        "english_table": built[EN_TABLE],
    }
    return rows, arm_report, root


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream-dir", type=Path, required=True)
    parser.add_argument("--english-dir", type=Path, required=True)
    parser.add_argument("--rime-dll", type=Path, required=True)
    parser.add_argument("--probe-exe", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    args = parser.parse_args()

    require(
        os.name == "nt"
        and os.environ.get("GITHUB_ACTIONS") == "true"
        and os.environ.get("HAGEMI_CORRECTION_AB_HOSTED") == "1",
        "Hosted smart-correction A/B test only",
    )
    temp = Path(os.environ["RUNNER_TEMP"])
    plain(args.probe_exe)
    plain(args.rime_dll)
    dll_hash = digest(args.rime_dll)

    lock_report = psb.verify_lock_and_licenses(REPO)
    lock = psb.load_json_strict(psb.LOCK_PATH)
    psb.verify_staged_upstream_dir(args.upstream_dir, lock)
    algebra_proof = psb.verify_smart_algebra_zero_collision()

    curated_dir = REPO / "data" / "dicts" / "curated"
    curated_rows = psb.load_curated_entries(curated_dir)
    cases: list[dict[str, str]] = []
    for name, expected in FIXTURES.items():
        cases.extend(load_fixed_cases(HERE / name, expected))
    cases.extend(
        {"id": f"cu_{i:03d}", "category": "curated", "pinyin": p.replace(" ", ""), "expected_word": w}
        for i, (w, p, _) in enumerate(curated_rows, start=1)
    )
    typo_rows, typo_sha = load_typo_cases(TYPO_CASES_PATH)
    cases.extend(typo_rows)
    require(len(cases) == len({c["id"] for c in cases}) == 395, "Expected 395-case combined correction suite")

    arm_rows: dict[str, list[dict[str, str]]] = {}
    arm_reports: dict[str, dict[str, Any]] = {}
    smart_root: Path | None = None
    for arm in ARMS:
        rows, rep, root = run_arm(
            temp, args.upstream_dir, curated_dir, args.english_dir, lock,
            args.probe_exe, args.rime_dll, dll_hash, cases, arm,
        )
        arm_rows[arm] = rows
        arm_reports[arm] = rep
        if arm == "smart":
            smart_root = root

    base_table = arm_reports["baseline"]["main_table"]
    for arm in ARMS:
        require(arm_reports[arm]["main_table"] == base_table,
                f"Main table bytes drifted across arms: {arm}")
    require(digest(args.rime_dll) == dll_hash, "Rime DLL mutated")

    assert smart_root is not None
    custom_res = subprocess.run(
        [str(smart_root / args.probe_exe.name), str(smart_root), "--custom-fuzzy-check"],
        cwd=smart_root,
        capture_output=True,
        timeout=180,
        check=False,
    )
    require(
        custom_res.returncode == 0,
        "Custom fuzzy preset include check failed: " + custom_res.stderr[-4000:].decode("utf-8", errors="replace"),
    )
    custom_fuzzy_report = parse_custom_fuzzy_check(custom_res.stdout, custom_res.stderr)

    comparison_rows, deltas = build_comparison(cases, arm_rows)
    spot_ids = {"aj_01", "aj_02", "aj_03", "tr_01", "tr_02", "tr_10", "oe_01", "fz_01", "fz_02", "cg_08", "cg_09", "eg_01", "eg_03"}
    spotlight = [r for r in comparison_rows if r["id"] in spot_ids]

    report = {
        "scope": "hosted_smart_correction_4arm_ab_evidence",
        "git_commit": os.environ["GITHUB_SHA"],
        "lock_sha256": lock_report["lock_sha256"],
        "schema_id": SCHEMA_ID,
        "grammar_language": GRAM_LANG,
        "rime_dll_sha256": dll_hash,
        "typo_cases_sha256": typo_sha,
        "combined_cases_count": len(cases),
        "combined_cases_sha256": sha(cases_bytes(cases)),
        "zero_collision_algebra_proof": algebra_proof,
        "arms": arm_reports,
        "deltas_vs_baseline": deltas,
        "custom_fuzzy_include": custom_fuzzy_report,
        "spotlight_rows": spotlight,
        "production_ready": False,
        "caveat": "Candidate 4-arm real-librime smart correction evaluation only; MSI default profile stays baseline until A/B evidence is reviewed.",
    }

    summary_md = render_summary_markdown(report)
    out = args.evidence_dir
    require(not out.exists() and not out.is_symlink(), "Evidence destination already exists")
    out.mkdir(parents=False, exist_ok=False)
    with (out / "comparison.tsv").open("x", encoding="utf-8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(comparison_rows[0]), delimiter="\t", lineterminator="\n")
        writer.writeheader()
        writer.writerows(comparison_rows)
    (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (out / "summary.md").write_text(summary_md, encoding="utf-8", newline="\n")

    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    print(summary_md)


if __name__ == "__main__":
    main()
