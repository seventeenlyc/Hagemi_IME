"""Hosted-only, non-production experiment: fixed Luna plus one independent pack."""
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from run_hosted import REPO, digest, inventory, parse_report, plain, require

HERE = Path(__file__).resolve().parent
PACK = "hagemi_modern_experimental"
SOURCE = PACK + ".dict.yaml"
TABLE = PACK + ".table.bin"
CANDIDATE_REV = "a148b7b66f373831e767ebb5095d5db56e148821ab1e74e8dc63b7545a1209fa"
FIXTURES = {
    "synthetic_cases.tsv": "32de09328b0fdf909943d4d30e422414a6e68ec55d6385af7ae706bda4eb2915",
    "holdout.tsv": "d4b2148ec150ef86961ff2568f6aa7b55ca5a6b4fa61f726b42ac4ff6a476154",
}
CANDIDATES = {
    "modern_general.tsv": ("adf13f77932371a268941e2d6ea4ffde69927a93a6e5d110eebc7fff2e8dc83d", 90),
    "modern_tech.tsv": ("f4edb4d8e8ee403fb860eaa64ce8b8c4088f5b2e0acb5805dce74fe8724ee5c1", 135),
}
CASE_FIELDS = ["id", "category", "pinyin", "expected_word"]
RESULT_FIELDS = ["id", "category", "expected_word", "rank", "top1"]


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def load_fixed_cases(path, expected):
    plain(path)
    raw = path.read_bytes()
    require(sha(raw) == expected and b"\r" not in raw and raw.endswith(b"\n"), "Fixed sample changed")
    rd = csv.DictReader(io.StringIO(raw.decode("utf-8")), delimiter="\t", quoting=csv.QUOTE_NONE)
    rows = list(rd)
    require(rd.fieldnames == CASE_FIELDS and len(rows) == 45, "Sample shape changed")
    require(len({r["id"] for r in rows}) == 45, "Duplicate sample ID")
    return rows


def load_curated(directory):
    rows = []
    seen = set()
    for name, (expected, count) in CANDIDATES.items():
        path = directory / name
        plain(path)
        raw = path.read_bytes()
        require(sha(raw) == expected and raw.endswith(b"\n") and b"\r" not in raw,
                "Pinned candidate bytes changed")
        lines = raw.decode("utf-8").splitlines()
        require(len(lines) == count, "Pinned candidate count changed")
        for line in lines:
            cols = line.split("\t")
            require(len(cols) in (3, 4) and (len(cols) == 3 or cols[3] == "true"),
                    "Candidate review column invalid")
            word, pinyin, priority = cols[:3]
            require(re.fullmatch(r"[\u4e00-\u9fff]{2,8}", word) is not None and
                    re.fullmatch(r"[a-z]+(?: [a-z]+)+", pinyin) is not None and
                    len(pinyin.split()) == len(word) and
                    re.fullmatch(r"[0-9]{1,3}", priority) is not None and
                    1 <= int(priority) <= 100 and word not in seen, "Invalid or repeated candidate")
            seen.add(word)
            rows.append((word, pinyin, int(priority)))
    return rows


def base_words(shared):
    """Do not guess weights; exclude exact textual entries from both base sources."""
    dictionary = (shared / "luna_pinyin.dict.yaml").read_text(encoding="utf-8-sig")
    lines = dictionary.splitlines()
    end = [i for i, line in enumerate(lines) if line.strip() == "..."]
    require(len(end) == 1 and any(line.strip() == "use_preset_vocabulary: true"
                                 for line in lines[:end[0]]), "Unexpected pinned Luna dictionary")
    # Pinned source has no custom import_tables. Refuse a changed dependency shape.
    require(not any(line.strip().startswith("import_tables:") for line in lines[:end[0]]),
            "Unexpected Luna import table")
    words = set()
    for src in (lines[end[0] + 1:], (shared / "essay.txt").read_text(encoding="utf-8-sig").splitlines()):
        for line in src:
            if line and not line.startswith("#"):
                word = line.split("\t", 1)[0].strip()
                if word:
                    words.add(word)
    require(len(words) > 10000, "Incomplete base vocabulary")
    return words


def create_pack(rows, existing):
    # Intentional artificial priorities, not corpus frequencies or inferred Luna weights.
    # Do not adapt weights after inspecting the fixed holdout.
    included = [(w, p, n) for w, p, n in rows if w not in existing]
    require(bool(included), "No independent pack entries")
    header = "# Hagemi experimental test-only pack\n---\nname: " + PACK + (
        "\nversion: '1.0'\nsort: by_weight\nuse_preset_vocabulary: false\n...\n")
    raw = (header + "".join(f"{w}\t{p}\t{n}\n" for w, p, n in included)).encode("utf-8")
    return raw, {w for w, _, _ in included}


def cases_bytes(rows):
    return ("\t".join(CASE_FIELDS) + "\n" +
            "".join("\t".join(row[k] for k in CASE_FIELDS) + "\n" for row in rows)).encode("utf-8")


def log_evidence(raw, packed):
    require(len(raw) <= 16 * 1024 * 1024, "A/B diagnostics exceed bound")
    diagnostics = "\n".join(raw.decode("utf-8", errors="replace").splitlines())
    loaded = re.search(r"loaded pack: " + re.escape(PACK) + r"[^\S\r\n]*$", diagnostics, re.MULTILINE) is not None
    require(loaded == packed, "Experimental pack loading contradicts arm")
    if packed:
        require(re.search(r"rebuilding pack '" + re.escape(PACK) + r"'[^\S\r\n]*$",
                          diagnostics, re.MULTILINE) is not None,
                "Fresh experimental pack compilation missing")
        for error in ("failed to build pack: " + PACK, "dropping entry '",
                      "invalid syllable in dictionary entry"):
            require(error not in diagnostics, "Pack compile reported rejected entry or table")
    machine = [line for line in diagnostics.splitlines() if line.startswith(("CONTROL ", "METRIC ", "SUMMARY "))]
    return ("\n".join(machine) + "\n").encode("utf-8")


def run_arm(temp, native, binary, source_inventory, dll_hash, cases, packed, pack_raw):
    root = Path(tempfile.mkdtemp(prefix="hagemi-rime-baseline-", dir=temp))
    shared = root / "shared"
    shutil.copytree(native / "data", shared)
    require(inventory(shared) == source_inventory, "Bad native staging copy")
    expected_inventory = dict(source_inventory)
    if packed:
        with (shared / SOURCE).open("xb") as out:
            out.write(pack_raw)
        expected_inventory[SOURCE] = (len(pack_raw), sha(pack_raw))
    require(inventory(shared) == expected_inventory, "Unexpected experimental inputs")
    raw = cases_bytes(cases)
    (root / "cases.tsv").write_bytes(raw)
    shutil.copyfile(binary, root / binary.name)
    shutil.copyfile(native / "rime.dll", root / "rime.dll")
    require(digest(root / "rime.dll") == dll_hash and digest(root / binary.name) == digest(binary),
            "Staged binary mismatch")
    result = subprocess.run([str(root / binary.name), str(root), "--ab-pack" if packed else "--ab-base"],
                            cwd=root, capture_output=True, timeout=180, check=False)
    require(result.returncode == 0, "Actual A/B probe failed: " +
            result.stderr[-4000:].decode("utf-8", errors="replace"))
    metrics = parse_report(result.stdout, log_evidence(result.stderr, packed), cases)
    build = root / "user/build"
    paths = inventory(build)
    require("luna_pinyin.table.bin" in paths and paths["luna_pinyin.table.bin"][0] > 0,
            "Main table missing")
    require((TABLE in paths) == packed and (not packed or paths[TABLE][0] > 0), "Pack table missing or unexpected")
    require(inventory(shared) == expected_inventory and digest(root / "cases.tsv") == sha(raw)
            and digest(root / "rime.dll") == dll_hash, "Probe mutated fixture inputs")
    data = list(csv.DictReader(io.StringIO(result.stdout.decode("utf-8")), delimiter="\t"))
    report = {"metrics": metrics, "main_table": paths["luna_pinyin.table.bin"],
              "pack_table": paths.get(TABLE), "pack_loaded": packed}
    # Keep no binaries, raw logs, or session/user databases in evidence.
    return data, report


def compare(cases, before, after, included, candidate_pairs):
    result = []
    groups = {}
    overlap_groups = {}
    legacy_regressions = []
    for case, a, b in zip(cases, before, after):
        x, y = int(a["rank"]), int(b["rank"])
        group = "curated" if case["category"] == "curated" else (
            "original" if case["id"].startswith(("cl_", "tm_", "pp_")) else "holdout")
        key = group + "/" + case["category"] if group != "curated" else (
            "curated/packed" if case["expected_word"] in included else "curated/exact_text_skipped")
        overlap = (case["expected_word"], case["pinyin"]) in candidate_pairs
        row = dict(id=case["id"], suite=group, category=case["category"],
                   expected_word=case["expected_word"], baseline_rank=x, packed_rank=y,
                   baseline_top1=a["top1"], packed_top1=b["top1"], pack_contains_text=case["expected_word"] in included,
                   curated_exact_pair=overlap)
        result.append(row)
        def accumulate(collection, name):
            count = collection.setdefault(name, dict(total=0, base_top1=0, pack_top1=0, base_top10=0,
                                                     pack_top10=0, improved=0, regressed=0))
            count["total"] += 1
            count["base_top1"] += x == 1
            count["pack_top1"] += y == 1
            count["base_top10"] += x > 0
            count["pack_top10"] += y > 0
            count["improved"] += (y or 11) < (x or 11)
            count["regressed"] += (y or 11) > (x or 11)
        accumulate(groups, key)
        if group != "curated":
            accumulate(overlap_groups, group + "/" + ("exact_pair_overlap" if overlap else "no_exact_pair_overlap"))
        if group != "curated" and case["category"] in ("common_legacy", "polyphone") and (y or 11) > (x or 11):
            legacy_regressions.append(case["id"])
    require(len(result) == len(cases) == len(before) == len(after), "Incomplete comparison")
    return result, groups, overlap_groups, legacy_regressions


def main():
    require(os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("HAGEMI_BASELINE_HOSTED") == "1", "Hosted test only")
    temp = Path(os.environ["RUNNER_TEMP"])
    native = REPO / "vendor/weasel/output"
    binary = REPO / "build-rime-baseline/Release/hagemi_baseline_probe.exe"
    dll = native / "rime.dll"
    for p in (binary, dll):
        plain(p)
    dll_hash = digest(dll)
    source = inventory(native / "data")
    require(len(source) == 68 and SOURCE not in source, "Pinned data count mismatch")
    from package_release_preview import read_static_data_report
    verified, data_hash = read_static_data_report(temp / "hagemi-static-data-report.json")
    require(verified == {"data/" + k: v for k, v in source.items()}, "Native report mismatch")
    candidates = load_curated(REPO / "data/dicts/curated")
    pack_raw, included = create_pack(candidates, base_words(native / "data"))
    cases = []
    for name, expected in FIXTURES.items():
        cases.extend(load_fixed_cases(HERE / name, expected))
    cases.extend(dict(id=f"cu_{i:03d}", category="curated", pinyin=p.replace(" ", ""), expected_word=w)
                 for i, (w, p, _) in enumerate(candidates, start=1))
    require(len(cases) == len({c["id"] for c in cases}) == 315, "Unexpected case suite")
    before, base_report = run_arm(temp, native, binary, source, dll_hash, cases, False, pack_raw)
    after, pack_report = run_arm(temp, native, binary, source, dll_hash, cases, True, pack_raw)
    require(base_report["main_table"] == pack_report["main_table"], "Base table bytes changed")
    require(inventory(native / "data") == source and digest(dll) == dll_hash, "Native inputs changed")
    candidate_pairs = {(w, p.replace(" ", "")) for w, p, _ in candidates}
    rows, groups, overlap_groups, regressions = compare(cases, before, after, included, candidate_pairs)
    # CI proves an honest experiment, not production quality. A negative ranking result is reported, not hidden.
    report = dict(git_commit=os.environ["GITHUB_SHA"], curated_commit=CANDIDATE_REV,
                  candidates={k: v[0] for k, v in CANDIDATES.items()}, fixed_cases=FIXTURES,
                  combined_cases_sha256=sha(cases_bytes(cases)), static_data_report_sha256=data_hash,
                  rime_dll_sha256=dll_hash, pack_source_sha256=sha(pack_raw), pack_source_bytes=len(pack_raw),
                  candidate_count=len(candidates), packed_count=len(included),
                  skipped_count=len(candidates)-len(included), baseline=base_report, experiment=pack_report,
                  groups=groups, fixed_suite_overlap=overlap_groups, legacy_regressions=regressions, production_ready=False,
                  caveat="Artificial priorities; exact text filter only; no personal profile, rollback, or license validation.")
    out = temp / "hagemi-rime-ab-evidence"
    out.mkdir()
    with (out / "comparison.tsv").open("x", encoding="utf-8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]), delimiter="\t", lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False))
    print("Actual isolated Rime A/B evidence complete; NOT a production integration gate.")


if __name__ == "__main__":
    main()
