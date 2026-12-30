"""Stage a separate, exact 69-member modern dictionary candidate.

No changes to native output, packaged preview, installed profile or legacy
68-member installer contract. Only verified hosted fixtures may call stage().
"""
import hashlib
import json
import os
from pathlib import Path
import re
import stat

from verify_installer_data import (
    ROOT, handle_version, identity, load_lock, plain_directory, plain_file_stat, verify_data,
)

PACK = "hagemi_modern_curated"
SOURCE = PACK + ".dict.yaml"
SCHEMA = "luna_pinyin.schema.yaml"
TABLE = PACK + ".table.bin"
CURATED = {
    "modern_general.tsv": ("adf13f77932371a268941e2d6ea4ffde69927a93a6e5d110eebc7fff2e8dc83d", 90),
    "modern_tech.tsv": ("f4edb4d8e8ee403fb860eaa64ce8b8c4088f5b2e0acb5805dce74fe8724ee5c1", 135),
}
HISTORICAL_PACK_SHA = "246ab85481a333b665d687ec825f941601ff633cd352f7915e66edd0fa068472"


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def require(ok, message):
    if not ok:
        raise ValueError(message)


def bounded_read(path, expected_size, expected_sha):
    path = Path(path)
    plain_directory(path.parent)
    before = plain_file_stat(path)
    require(before.st_size == expected_size and 0 < expected_size <= 32 * 1024 * 1024,
            "Pinned member size mismatch")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        require(stat.S_ISREG(opened.st_mode) and identity(opened) == identity(before),
                "Pinned member identity mismatch")
        raw = stream.read(expected_size + 1)
        require(handle_version(os.fstat(stream.fileno())) == handle_version(opened),
                "Pinned member mutated during read")
    plain_directory(path.parent)
    require(identity(plain_file_stat(path)) == identity(before) and len(raw) == expected_size
            and sha(raw) == expected_sha, "Pinned member bytes mismatch")
    return raw


def parse_curated(raw, count, pinned_sha):
    require(sha(raw) == pinned_sha and raw.endswith(b"\n") and b"\r" not in raw,
            "Curated pin mismatch")
    rows = []
    for line in raw.decode("utf-8").splitlines():
        cols = line.split("\t")
        require(len(cols) in (3, 4) and (len(cols) == 3 or cols[3] == "true"),
                "Curated review column invalid")
        word, pinyin, weight = cols[:3]
        require(re.fullmatch(r"[\u4e00-\u9fff]{2,8}", word) is not None and
                re.fullmatch(r"[a-z]+(?: [a-z]+)+", pinyin) is not None and
                len(pinyin.split()) == len(word) and re.fullmatch(r"[0-9]{1,3}", weight)
                and 1 <= int(weight) <= 100, "Curated row invalid")
        rows.append((word, pinyin, int(weight)))
    require(len(rows) == count and len({w for w, _, _ in rows}) == count,
            "Curated rows/count mismatch")
    return rows


def existing_words(dictionary, essay):
    lines = dictionary.decode("utf-8-sig").splitlines()
    end = [i for i, line in enumerate(lines) if line.strip() == "..."]
    require(len(end) == 1 and any(line.strip() == "use_preset_vocabulary: true"
                                 for line in lines[:end[0]]) and
            not any(line.strip().startswith("import_tables:") for line in lines[:end[0]]),
            "Unexpected pinned Luna dictionary shape")
    words = set()
    for source in (lines[end[0]+1:], essay.decode("utf-8-sig").splitlines()):
        for line in source:
            if line and not line.startswith("#"):
                word = line.split("\t", 1)[0].strip()
                if word:
                    words.add(word)
    require(len(words) > 10000, "Incomplete base vocabulary")
    return words


def build_pack(rows, existing):
    require(len(rows) == len({w for w, _, _ in rows}) == 225, "Candidate set changed")
    selected = [(w, p, n) for w, p, n in rows if w not in existing]
    require(len(selected) == 211, "Independent pack counted differently")
    # Bind every selected reading, artificial weight and order to the actual
    # prior 315-case experiment, not merely a count or a supplier assertion.
    suffix = "\nversion: '1.0'\nsort: by_weight\nuse_preset_vocabulary: false\n...\n"
    body = "".join(f"{w}\t{p}\t{n}\n" for w, p, n in selected)
    historical = ("# Hagemi experimental test-only pack\n---\nname: hagemi_modern_experimental"
                  + suffix + body).encode("utf-8")
    require(sha(historical) == HISTORICAL_PACK_SHA, "Historical A/B pack bytes differ")
    return ("# Hagemi curated increment (candidate)\n---\nname: " + PACK + suffix + body).encode("utf-8")


def project_schema(raw):
    newline = b"\r\n" if b"\r\n" in raw else b"\n"
    require(b"\r" not in raw.replace(newline, b"") and
            not (newline == b"\r\n" and b"\n" in raw.replace(newline, b"")),
            "Mixed schema line endings")
    anchor = newline + b"translator:" + newline
    require(raw.count(anchor) == 1 and not re.search(rb"(?m)^[ \t]*packs[ \t]*:", raw),
            "Unexpected pinned schema layout")
    changed = raw.replace(anchor, anchor + b"  packs: [" + PACK.encode("ascii") + b"]" + newline, 1)
    require(changed.replace(b"  packs: [" + PACK.encode("ascii") + b"]" + newline, b"", 1) == raw,
            "Projection reversibility failure")
    return changed


def stage(native, fixture, expected_static):
    # A purpose-built helper, not a general directory copier. The only
    # possible input is this checkout's native build; output is a new
    # subdirectory of a direct runner-temp profile fixture.
    require(os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("RUNNER_ENVIRONMENT") == "github-hosted" and
            os.environ.get("GITHUB_REPOSITORY") == "seventeenlyc/Hagemi_IME" and
            os.environ.get("HAGEMI_CURATED_PROJECTION_HOSTED") == "1", "Hosted candidate only")
    native = plain_directory(native)
    require(native == plain_directory(ROOT / "vendor/weasel/output"), "Unexpected native source")
    fixture = plain_directory(fixture)
    require(fixture.parent == plain_directory(Path(os.environ["RUNNER_TEMP"])) and
            fixture.name.startswith("hagemi-rime-profile-"), "Unexpected candidate fixture")
    output = fixture / "projected"
    require(not output.exists() and not output.is_symlink(), "Candidate target exists")
    verified = verify_data(native, load_lock(ROOT / "native-dependencies.lock.json"),
                           load_lock(ROOT / "installer/production_data.lock.json"),
                           load_lock(ROOT / "upstream.lock.json"))
    locked = {m["source"]: (m["size"], m["sha256"]) for m in verified["assets"]}
    require(len(locked) == 68 and locked == expected_static and "data/" + SOURCE not in locked,
            "Baseline report mismatch")
    files = {name: bounded_read(native / name, size, digest) for name, (size, digest) in locked.items()}
    candidate_rows = []
    for name, (digest, count) in CURATED.items():
        path = ROOT / "data/dicts/curated" / name
        raw = bounded_read(path, plain_file_stat(path).st_size, digest)
        candidate_rows.extend(parse_curated(raw, count, digest))
    original_schema = files["data/" + SCHEMA]
    files["data/" + SOURCE] = build_pack(candidate_rows, existing_words(
        files["data/luna_pinyin.dict.yaml"], files["data/essay.txt"]))
    files["data/" + SCHEMA] = project_schema(original_schema)
    output.mkdir()
    for name, raw in sorted(files.items()):
        path = output / name
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as dst:
            dst.write(raw)
    projected = {name: (len(raw), sha(raw)) for name, raw in sorted(files.items())}
    for name, (size, digest) in projected.items():
        bounded_read(output / name, size, digest)
    actual = {p.relative_to(output).as_posix() for p in output.rglob("*") if p.is_file()}
    require(actual == set(projected) and len(projected) == 69 and
            all(projected[k] == v for k, v in locked.items() if k != "data/" + SCHEMA),
            "Projected inventory mismatch")
    report = dict(scope="hosted_curated_data_projection", baseline_count=68, projected_count=69,
                  curated_count=225, included_count=211, exact_text_excluded=14,
                  prior_experiment_pack_sha256=HISTORICAL_PACK_SHA, original_schema_sha256=sha(original_schema),
                  pack_sha256=projected["data/" + SOURCE][1], projected_schema_sha256=projected["data/" + SCHEMA][1],
                  assets=[dict(source=k, size=v[0], sha256=v[1]) for k, v in projected.items()],
                  production_ready=False, license_payload_verified=False, installer_created=False)
    return output / "data", report
