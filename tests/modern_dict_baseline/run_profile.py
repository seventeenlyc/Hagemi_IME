"""Hosted-only persistent *synthetic* profile, no paths accepted from callers."""
import json
import sys
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time

from run_hosted import REPO, digest, inventory, plain, require
from run_ab import PACK, SOURCE, TABLE, base_words, create_pack, load_curated, sha

MARKER = b"HAGEMI-IME-096 synthetic profile v1\n"
SCHEMA = "luna_pinyin.schema.yaml"
SEEDS = {
    "default.custom.yaml": b"patch:\n  menu/page_size: 10\n  ascii_composer/switch_key/Shift_L: commit_code\n  ascii_composer/switch_key/Shift_R: commit_code\n",
    "luna_pinyin.custom.yaml": b"patch:\n  translator/enable_user_dict: true\n  switches/@2/reset: 1\n",
    "weasel.custom.yaml": b"# synthetic existing personal setting\npatch:\n  style/font_point: 14\n",
}
TARGETS = {"时节", "视界", "十届", "诗界"}


def enable_schema(raw):
    newline = b"\r\n" if b"\r\n" in raw else b"\n"
    require(b"\r" not in raw.replace(newline, b"") and
            not (newline == b"\r\n" and b"\n" in raw.replace(newline, b"")),
            "Mixed schema line endings")
    anchor = newline + b"translator:" + newline
    require(raw.count(anchor) == 1 and b"\n  packs:" not in raw,
            "Unexpected locked schema layout")
    return raw.replace(anchor, anchor + b"  packs: [" + PACK.encode("ascii") + b"]" + newline, 1)


def parse_phase(stdout, stderr, phase, target=None, pack_name=PACK):
    require(len(stdout) <= 1024 and len(stderr) <= 16 * 1024 * 1024, "Unexpected evidence size")
    match = re.fullmatch(r"PROFILE\t([^\t\r\n]+)\t(\d+)\t(\d+)\t(\d+)\t(\d+)\t(\d+)\n",
                         stdout.decode("utf-8"))
    require(match is not None, "Invalid actual profile report")
    word = match[1]
    before, commits, learned, modern, legacy = map(int, match.groups()[1:])
    require(word in TARGETS and (target is None or target == word) and learned == legacy == 1
            and 0 <= modern <= 10, "Invalid learning result")
    require((2 <= before <= 10 and commits == 30) if phase == "train" else
            (before == commits == 0), "Unexpected training activity")
    logs = "\n".join(stderr.decode("utf-8", errors="replace").splitlines())
    require(logs.splitlines().count("PROFILE_SCHEMA_PACKS=" + ("1" if phase == "pack" else "0")) == 1 and
            sum(line.startswith("PROFILE_SCHEMA_PACKS=") for line in logs.splitlines()) == 1,
            "Deployed schema pack evidence missing or contradictory")
    loaded = re.search(r"loaded pack: " + re.escape(pack_name) + r"[^\S\r\n]*$", logs, re.MULTILINE) is not None
    require(loaded == (phase == "pack"), "Pack loading state contradicts phase")
    if phase == "pack":
        if pack_name != PACK:
            require(logs.splitlines().count("CURATED_CONTROLS_TOP1=4") == 1, "Curated controls evidence missing")
        require(re.search(r"rebuilding pack '" + re.escape(pack_name) + r"'[^\S\r\n]*$", logs, re.MULTILINE) is not None,
                "Missing initial independent pack build")
        require(modern == 1, "Pack positive control not first")
        for error in ("failed to build pack: " + pack_name, "dropping entry '", "invalid syllable in dictionary entry"):
            require(error not in logs, "Pack compilation rejected input")
    return dict(target=word, before=before, commits=commits, learned_rank=learned,
                modern_rank=modern, legacy_rank=legacy, pack_loaded=loaded, deployed_pack_count=int(loaded))


def check_profile(root, pack_table=TABLE):
    for name, expected in SEEDS.items():
        path = root / "user" / name
        plain(path)
        require(path.read_bytes() == expected, "Existing user config changed")
    paths = inventory(root / "user")
    db = {k: v for k, v in paths.items() if k.startswith("luna_pinyin.userdb/") and v[0] > 0}
    require(db, "No real nonempty persistent user database")
    table = paths.get("build/luna_pinyin.table.bin")
    require(table and table[0] > 0, "Missing main table")
    return table, len(db), paths.get("build/" + pack_table)


def require_stale_pack(expected, actual):
    require(expected is not None and expected[0] > 0 and actual == expected,
            "Previously compiled pack missing or changed")


def write_schema_revision(source, compiled, content):
    # Rime 1.19.0 checks second-granularity source timestamps. Advance
    # by actually waiting; never set a future mtime or fake build evidence.
    plain(source)
    plain(compiled)
    last = max(int(source.stat().st_mtime), int(compiled.stat().st_mtime))
    deadline = time.monotonic() + 10
    while int(time.time()) <= last:
        require(time.monotonic() < deadline, "Schema revision timestamp did not advance")
        time.sleep(0.1)
    source.write_bytes(content)
    require(int(source.stat().st_mtime) > last, "Schema revision timestamp not distinct")


def require_rejection(root, binary, args, diagnostic):
    invalid = subprocess.run([str(root / binary.name), *args], cwd=root,
                             capture_output=True, timeout=10, check=False)
    require(invalid.returncode == 2 and not invalid.stdout and
            invalid.stderr.decode("utf-8", errors="replace").strip() == "profile error: " + diagnostic,
            "Expected exact probe entry rejection")


def print_report(report):
    # GitHub Windows Runner's redirected stdout may be CP1252. Keep the
    # UTF-8 artifact unchanged and emit ASCII-safe, round-trippable JSON.
    print(json.dumps(report, ensure_ascii=True))


def main(curated=False):
    require(os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("HAGEMI_PROFILE_HOSTED") == "1", "Hosted test only")
    temp = Path(os.environ["RUNNER_TEMP"])
    native = REPO / "vendor/weasel/output"
    source = inventory(native / "data")
    require(len(source) == 68 and SOURCE not in source, "Pinned data count mismatch")
    from package_release_preview import read_static_data_report
    verified, report_hash = read_static_data_report(temp / "hagemi-static-data-report.json")
    require(verified == {"data/" + k: v for k, v in source.items()}, "Native report mismatch")
    binary = REPO / "build-rime-baseline/Release/hagemi_profile_probe.exe"
    dll = native / "rime.dll"
    for p in (binary, dll):
        plain(p)
    dll_hash, binary_hash = digest(dll), digest(binary)
    pack, included = create_pack(load_curated(REPO / "data/dicts/curated"), base_words(native / "data"))
    require("智能体" in included, "Missing modern positive control")
    root = Path(tempfile.mkdtemp(prefix="hagemi-rime-profile-", dir=temp))
    shared, user = root / "shared", root / "user"
    shutil.copytree(native / "data", shared)
    require(inventory(shared) == source, "Staged data mismatch")
    user.mkdir()
    (root / "fixture.marker").write_bytes(MARKER)
    for name, data in SEEDS.items():
        (user / name).write_bytes(data)
    shutil.copyfile(binary, root / binary.name)
    shutil.copyfile(dll, root / dll.name)
    require(digest(root / dll.name) == dll_hash and digest(root / binary.name) == binary_hash, "Staged binary mismatch")
    require_rejection(root, binary, (str(root / "shared"), "base"), "Unexpected fixture root.")
    require_rejection(root, binary, (str(root), "unrecognized"), "Unknown phase.")
    # Exact same otherwise valid fixture, but invalid marker, in train phase
    # (no existing userdb required); a later missing-db failure cannot pass.
    (root / "fixture.marker").write_bytes(b"wrong-marker\n")
    try:
        require_rejection(root, binary, (str(root), "train"), "Unexpected fixture root.")
    finally:
        (root / "fixture.marker").write_bytes(MARKER)
    require(inventory(user) == {k: (len(v), sha(v)) for k, v in SEEDS.items()},
            "Rejection mutated user fixture")
    schema = (shared / SCHEMA).read_bytes()
    enabled = enable_schema(schema)
    pack_name, pack_source, pack_table = PACK, SOURCE, TABLE
    projection = None
    if curated:
        from project_modern_dictionary import stage, PACK as C_PACK, SOURCE as C_SOURCE, TABLE as C_TABLE
        data, projection = stage(native, root, verified)
        pack_name, pack_source, pack_table = C_PACK, C_SOURCE, C_TABLE
        enabled = (data / SCHEMA).read_bytes()
        pack = (data / pack_source).read_bytes()
        require(sha(pack) == projection["pack_sha256"] and sha(enabled) == projection["projected_schema_sha256"],
                "Candidate projected byte mismatch")
        projected = {m["source"].removeprefix("data/"): (m["size"], m["sha256"]) for m in projection["assets"]}
        require(inventory(data) == projected, "Candidate inventory mismatch")
    expected = dict(source)
    results = {}
    target = None
    main_table = None
    previous_pack = None
    compiled_schema = user / "build" / SCHEMA
    for phase in ("train", "base", "pack", "rollback"):
        if phase == "pack":
            write_schema_revision(shared / SCHEMA, compiled_schema, enabled)
            with (shared / pack_source).open("xb") as out:
                out.write(pack)
            expected[SCHEMA] = len(enabled), sha(enabled)
            expected[pack_source] = len(pack), sha(pack)
        elif phase == "rollback":
            # Restore exact original schema; leave compiled pack/source in sandbox,
            # demonstrating they cannot be loaded solely by being present on disk.
            require_stale_pack(previous_pack, inventory(user / "build").get(pack_table))
            write_schema_revision(shared / SCHEMA, compiled_schema, schema)
            expected[SCHEMA] = source[SCHEMA]
        require(inventory(shared) == expected, "Unexpected shared inputs before phase")
        proc = subprocess.run([str(root / binary.name), str(root), "curated" if curated and phase == "pack" else phase], cwd=root,
                              capture_output=True, timeout=180, check=False)
        require(proc.returncode == 0, "Profile phase failed: " + phase + ": " +
                proc.stderr[-4000:].decode("utf-8", errors="replace"))
        outcome = parse_phase(proc.stdout, proc.stderr, phase, target, pack_name)
        if target is None:
            target = outcome["target"]
            (root / "learned.txt").write_bytes(target.encode("utf-8"))
        table, db_count, observed_pack = check_profile(root, pack_table)
        if main_table is None:
            main_table = table
        require(table == main_table, "Main dictionary table changed")
        if phase == "pack":
            require(observed_pack is not None and observed_pack[0] > 0, "Pack table missing")
            previous_pack = observed_pack
        elif phase == "rollback":
            require_stale_pack(previous_pack, observed_pack)
        require(phase not in ("train", "base") or observed_pack is None, "Unexpected baseline pack table")
        if curated and phase == "pack":
            require(inventory(shared) == projected, "Actual deployed shared inputs differ from candidate")
        require(inventory(shared) == expected and digest(root / dll.name) == dll_hash and
                digest(root / binary.name) == binary_hash, "Probe mutated shared input")
        results[phase] = dict(outcome, userdb_nonempty_files=db_count, pack_table=observed_pack)
        if curated and phase == "pack":
            results[phase]["curated_controls_top1"] = 4
    require(results["train"]["modern_rank"] == results["base"]["modern_rank"] == results["rollback"]["modern_rank"] == 0,
            "Modern positive control did not return to baseline")
    require(inventory(native / "data") == source and digest(dll) == dll_hash, "Native inputs changed")
    report = dict(git_commit=os.environ["GITHUB_SHA"], static_data_report_sha256=report_hash,
                  rime_dll_sha256=dll_hash, probe_sha256=binary_hash, pack_source_sha256=sha(pack),
                  main_table=main_table, config_sha256={k: sha(v) for k, v in SEEDS.items()},
                  phases=results, production_ready=False,
                  caveat="Synthetic existing-profile only; no real user data, installer upgrade, or production integration.")
    out = temp / ("hagemi-rime-curated-projection-evidence" if curated else "hagemi-rime-profile-evidence")
    out.mkdir()
    if curated:
        projection_raw = (json.dumps(projection, sort_keys=True, indent=2) + "\n").encode("utf-8")
        (out / "projection.json").write_bytes(projection_raw)
        report["projection_sha256"] = sha(projection_raw)
        report["scope"] = "hosted_curated_projection_profile"
        report["caveat"] = "Isolated 69-data candidate, no installer/package or distribution/license approval."
    (out / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print_report(report)


if __name__ == "__main__":
    require(sys.argv[1:] in ([], ["--curated-projection"]), "Unknown profile mode")
    main(curated=sys.argv[1:] == ["--curated-projection"])
