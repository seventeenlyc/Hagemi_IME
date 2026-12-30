"""Run exactly the pinned hosted native build's Luna data, not a user profile."""
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
import sys

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def plain(path):
    info = path.lstat()
    require(not path.is_symlink() and not (
        getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    ), "Unexpected fixture link")
    require(path.is_dir() or (path.is_file() and info.st_nlink == 1), "Unexpected fixture file type")


def inventory(path):
    result = {}
    plain(path)
    for p in sorted(path.rglob("*")):
        plain(p)
        if p.is_file():
            result[p.relative_to(path).as_posix()] = (p.stat().st_size, digest(p))
    return result


def parse_report(raw, diagnostics, cases):
    require(len(raw) <= 256 * 1024 and len(diagnostics) <= 1024 * 1024,
            "Probe output exceeds bounds")
    require(raw.endswith(b"\n") and b"\r" not in raw, "Not LF TSV")
    fields = ["id", "category", "expected_word", "rank", "top1"]
    reader = csv.DictReader(io.StringIO(raw.decode("utf-8")), delimiter="\t", quoting=csv.QUOTE_NONE)
    require(reader.fieldnames == fields, "Probe header mismatch")
    rows = list(reader)
    require(len(rows) == len(cases), "Incomplete probe")
    summary = {}
    for row, case in zip(rows, cases):
        require(set(row) == set(fields) and all(row[k] is not None for k in fields),
                "Malformed result")
        require(all(row[k] == case[k] for k in fields[:3]), "Case identity mismatch")
        require(re.fullmatch(r"[0-9]|10", row["rank"]) is not None and row["top1"],
                "Invalid rank or top candidate")
        rank = int(row["rank"])
        require((rank == 1) == (row["top1"] == row["expected_word"]),
                "Top-1 rank inconsistent")
        counts = summary.setdefault(row["category"], dict(total=0, top1=0, top10=0))
        counts["total"] += 1
        counts["top1"] += rank == 1
        counts["top10"] += rank > 0
    logs = diagnostics.decode("utf-8", errors="replace").splitlines()
    require(logs.count("CONTROL deploy_success=1 zh_hans_conversion=1") == 1,
            "Missing successful deployment and actual conversion control")
    metrics = [re.fullmatch(r"METRIC deploy_ms=(\d+) generated_bytes=(\d+) schema=luna_pinyin cases=(\d+)", x)
               for x in logs if x.startswith("METRIC ")]
    require(len(metrics) == 1 and metrics[0] is not None, "Missing or invalid deployment metrics")
    ms, size, count = map(int, metrics[0].groups())
    require(count == len(rows) and size > 0, "Invalid measured deployment")
    declared = {}
    for line in logs:
        if not line.startswith("SUMMARY "):
            continue
        match = re.fullmatch(r"SUMMARY category=([a-z_]+) total=(\d+) top1=(\d+) top10=(\d+)", line)
        require(match is not None and match[1] not in declared, "Invalid summary")
        declared[match[1]] = dict(zip(("total", "top1", "top10"), map(int, match.groups()[1:])))
    require(summary == declared, "Probe metrics inconsistent")
    return dict(deploy_ms=ms, generated_bytes=size, groups=summary)


def main():
    require(os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("HAGEMI_BASELINE_HOSTED") == "1", "Hosted test only")
    temp = Path(os.environ["RUNNER_TEMP"])
    native = REPO / "vendor/weasel/output"
    cases_file = Path(__file__).with_name("synthetic_cases.tsv")
    require(digest(cases_file) == "32de09328b0fdf909943d4d30e422414a6e68ec55d6385af7ae706bda4eb2915",
            "Fixed case bytes changed")
    cases = list(csv.DictReader(io.StringIO(cases_file.read_bytes().decode("utf-8")), delimiter="\t"))
    source = inventory(native / "data")
    require(len(source) == 68, "Pinned data inventory count mismatch")
    from package_release_preview import read_static_data_report
    verified, data_report_hash = read_static_data_report(temp / "hagemi-static-data-report.json")
    require(verified == {"data/" + k: v for k, v in source.items()},
            "Native files differ from 68-element static data report")
    # Upstream file hash proof has already run as a fail-closed native CI step.
    # Check the original and the isolated staging copy again around the probe.
    dll = native / "rime.dll"
    plain(dll)
    dll_hash = digest(dll)
    root = Path(tempfile.mkdtemp(prefix="hagemi-rime-baseline-", dir=temp))
    shutil.copytree(native / "data", root / "shared")
    shutil.copyfile(cases_file, root / "cases.tsv")
    require(inventory(root / "shared") == source, "Staged data differs")
    require(digest(root / "cases.tsv") == digest(cases_file), "Staged case bytes differ")
    binary = REPO / "build-rime-baseline/Release/hagemi_baseline_probe.exe"
    plain(binary)
    shutil.copyfile(binary, root / binary.name)
    shutil.copyfile(dll, root / "rime.dll")
    require(digest(root / "rime.dll") == dll_hash, "Staged Rime DLL differs")
    # A separate process, not the caller's desktop or real profile.
    # No user profile: a previous fixture directory must fail on repetition.
    result = subprocess.run([str(root / binary.name), str(root)], cwd=root,
                            capture_output=True, timeout=180, check=False)
    if result.returncode != 0:
        raise RuntimeError(f"Rime probe failed with {result.returncode}: " +
                           result.stderr[-4000:].decode("utf-8", errors="replace"))
    metrics = parse_report(result.stdout, result.stderr, cases)
    user_before = inventory(root / "user")
    already_exists = subprocess.run([str(root / binary.name), str(root)], cwd=root,
                                    capture_output=True, timeout=15, check=False)
    require(already_exists.returncode == 2 and not already_exists.stdout and
            already_exists.stderr.strip() == b"error: User fixture must be fresh.",
            "Existing user directory was not refused for the expected reason")
    require(inventory(root / "user") == user_before, "Existing user fixture changed")
    require(inventory(root / "shared") == source and inventory(native / "data") == source,
            "Shared data changed")
    require(digest(root / "rime.dll") == dll_hash and digest(dll) == dll_hash, "Rime DLL changed")
    # Keep only measurements, no generated user database or executable.
    out = temp / "hagemi-rime-baseline-evidence"
    out.mkdir()
    (out / "candidates.tsv").write_bytes(result.stdout)
    report = {"git_commit": os.environ["GITHUB_SHA"], "rime_dll_sha256": dll_hash,
              "static_data_report_sha256": data_report_hash,
              "cases_sha256": digest(cases_file), "case_count": len(cases), **metrics}
    (out / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False))
    print("Actual locked Luna Rime baseline PASS; no physical keyboard or new dictionary tested.")


if __name__ == "__main__":
    main()
