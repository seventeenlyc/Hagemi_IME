#!/usr/bin/env python3
"""Offline lock verifier, pinned upstream fetcher, and deterministic Rime
English dictionary builder for Hagemi IME.

Design goals:
- Pure open-source compliance: pins SCOWL / ESDB v2 (`en-wl/wordlist`, HPND
  permissive license) by exact 40-hex commit SHA, byte size, git-blob SHA-1,
  and SHA-256, accompanied by verbatim `installer/licenses/SCOWL_ESDB_LICENSE.txt`.
- Strict length >= 4 filter (`^[A-Za-z]{4,28}$`) so 1..3-letter pinyin
  syllables (`wo`, `ni`, `he`, `she`, `can`, `men`, `ren`, ...) are NEVER
  polluted by short English words.
- Excludes Australian-only (`[AU`) and rare/Scrabble (> level 60) entries,
  layers reviewed GPL-3.0 curated modern tech/AI/brand terms from
  `data/dicts/curated/english_modern.tsv`, and generates deterministic
  `hagemi_english.dict.yaml` + `hagemi_english.schema.yaml`.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from typing import Any

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")

ROOT = Path(__file__).resolve().parents[1]
LOCK_PATH = ROOT / "installer" / "english_dict.lock.json"
CURATED_ENGLISH_PATH = ROOT / "data" / "dicts" / "curated" / "english_modern.tsv"

SCHEMA_VERSION = 1
MIN_WORD_LEN = 4
MAX_WORD_LEN = 28
MAX_SCOWL_LEVEL = 60
MAX_MEMBER_BYTES = 32 * 1024 * 1024
MAX_LOCK_BYTES = 256 * 1024

ALLOWED_REPO = "en-wl/wordlist"
ALLOWED_SPDX = frozenset({"HPND"})
HEX40_RE = re.compile(r"^[0-9a-f]{40}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
WORD_RE = re.compile(rf"^[A-Za-z]{{{MIN_WORD_LEN},{MAX_WORD_LEN}}}$")
ESDB_LINE_RE = re.compile(r"^(\d+)\s*([^:]*):\s+(.+)$")

CURATED_ENGLISH_PIN: tuple[str, int] = (
    "095ecffcd672870a7a84fd4c71c5822e88efd618944608a57a1aa94461a05a0b",
    181,
)
ALLOWED_CATEGORIES = frozenset({
    "tech_brand",
    "tech_lang",
    "tech_tool",
    "tech_term",
    "ai_brand",
    "ai_tool",
    "ai_term",
    "dev_term",
})

TIER_WEIGHT: dict[int, int] = {
    10: 1000,
    20: 800,
    35: 500,
    40: 300,
    50: 150,
    60: 50,
}

DICT_NAME = "hagemi_english"
SCHEMA_ID = "hagemi_english"
LICENSE_NAME = "SCOWL_ESDB_LICENSE.txt"


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def sha256_bytes(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def git_blob_sha1(raw: bytes) -> str:
    return hashlib.sha1(f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest()


def _unique_object(items: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in items:
        require(key not in out, f"duplicate JSON key: {key!r}")
        out[key] = value
    return out


def _reject_constant(value: str) -> Any:
    raise ValueError(f"invalid JSON constant: {value!r}")


def _is_reparse(path: Path) -> bool:
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    )


def plain_directory(path: Path) -> Path:
    require(".." not in path.parts, f"unsafe directory traversal: {path}")
    resolved = path.absolute()
    require(not resolved.drive.startswith("\\\\"), f"network directory forbidden: {path}")
    for comp in [*reversed(resolved.parents), resolved]:
        require(comp.exists() or comp.is_symlink(), f"missing directory component: {comp}")
        require(not _is_reparse(comp) and comp.is_dir(), f"linked or non-directory path: {comp}")
    return resolved


def read_stable(path: Path, max_bytes: int, expected_size: int | None = None) -> bytes:
    path = Path(path)
    plain_directory(path.parent)
    info = path.lstat()
    require(
        stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and not _is_reparse(path),
        f"unexpected or linked file: {path.name}",
    )
    require(0 < info.st_size <= max_bytes, f"file size out of bounds: {path.name}")
    if expected_size is not None:
        require(info.st_size == expected_size, f"file size mismatch: {path.name}")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        require(
            stat.S_ISREG(opened.st_mode)
            and (opened.st_dev, opened.st_ino, opened.st_size, opened.st_nlink)
            == (info.st_dev, info.st_ino, info.st_size, info.st_nlink),
            f"file identity changed while reading: {path.name}",
        )
        raw = stream.read(max_bytes + 1)
    require(len(raw) == info.st_size, f"short or overflowing read: {path.name}")
    return raw


def load_json_strict(path: Path) -> dict[str, Any]:
    raw = read_stable(path, MAX_LOCK_BYTES)
    data = json.loads(
        raw.decode("utf-8", errors="strict"),
        object_pairs_hook=_unique_object,
        parse_constant=_reject_constant,
    )
    require(isinstance(data, dict), f"JSON root must be object: {path.name}")
    return data


def validate_lock_schema(lock: dict[str, Any]) -> None:
    require(lock.get("schema_version") == SCHEMA_VERSION, "unsupported english_dict lock schema_version")
    require(lock.get("scope") == "english_dictionary_candidate", "unexpected english_dict lock scope")
    require(lock.get("production_release_ready") is False, "production_release_ready must be false")
    require(lock.get("min_word_length") == MIN_WORD_LEN, f"min_word_length must be {MIN_WORD_LEN}")
    require(lock.get("max_word_length") == MAX_WORD_LEN, f"max_word_length must be {MAX_WORD_LEN}")
    require(lock.get("max_scowl_level") == MAX_SCOWL_LEVEL, f"max_scowl_level must be {MAX_SCOWL_LEVEL}")
    require(lock.get("max_member_bytes") == MAX_MEMBER_BYTES, "unexpected max_member_bytes")

    src = lock.get("upstream_source")
    require(isinstance(src, dict), "missing upstream_source object")
    require(src.get("repo") == ALLOWED_REPO, f"unapproved English dict repo: {src.get('repo')!r}")
    require(src.get("url") == f"https://github.com/{ALLOWED_REPO}.git", "unexpected upstream URL")
    require(isinstance(src.get("commit"), str) and HEX40_RE.fullmatch(src["commit"]),
            "upstream commit must be a pinned 40-hex SHA")
    require(src.get("spdx") in ALLOWED_SPDX, f"unapproved SPDX license: {src.get('spdx')!r}")
    require(src.get("license_file") == f"installer/licenses/{LICENSE_NAME}", "unexpected license_file")
    require(src.get("package_license_target") == f"licenses/{LICENSE_NAME}", "unexpected package_license_target")

    files = src.get("files")
    require(isinstance(files, list) and len(files) == 3, "expected exactly 3 pinned SCOWL files")
    seen_paths: list[str] = []
    for entry in files:
        require(isinstance(entry, dict), "file entry must be object")
        rel = entry.get("path")
        size = entry.get("size")
        blob = entry.get("git_blob_sha1")
        sha = entry.get("sha256")
        require(isinstance(rel, str) and rel in ("data/scowl-pre.txt", "data/hacker", "Copyright"),
                f"unexpected pinned SCOWL path: {rel!r}")
        require(isinstance(size, int) and 0 < size <= MAX_MEMBER_BYTES, f"invalid size for {rel}")
        require(isinstance(blob, str) and HEX40_RE.fullmatch(blob), f"invalid git_blob_sha1 for {rel}")
        require(isinstance(sha, str) and HEX64_RE.fullmatch(sha), f"invalid sha256 for {rel}")
        seen_paths.append(rel)
    require(seen_paths == ["data/scowl-pre.txt", "data/hacker", "Copyright"], "SCOWL file list mismatch")

    licenses = lock.get("licenses")
    require(isinstance(licenses, list) and len(licenses) == 1, "expected exactly 1 license entry")
    lic = licenses[0]
    require(isinstance(lic, dict) and lic.get("spdx") in ALLOWED_SPDX, "invalid license entry")
    require(lic.get("repo_path") == f"installer/licenses/{LICENSE_NAME}", "unexpected license repo_path")
    require(lic.get("package_target") == f"licenses/{LICENSE_NAME}", "unexpected license package_target")
    copyright_entry = files[2]
    require(
        lic.get("size") == copyright_entry["size"]
        and lic.get("git_blob_sha1") == copyright_entry["git_blob_sha1"]
        and lic.get("sha256") == copyright_entry["sha256"],
        "license pin must exactly match upstream Copyright file pin",
    )


def load_curated_english(tsv_path: Path = CURATED_ENGLISH_PATH, *, check_pin: bool = True) -> tuple[list[tuple[str, str, int, str]], str]:
    raw = read_stable(tsv_path, 1024 * 1024)
    digest = sha256_bytes(raw)
    require(raw.endswith(b"\n") and b"\r" not in raw and not raw.startswith(b"\xef\xbb\xbf"),
            f"curated English TSV must be UTF-8 LF without BOM: {tsv_path.name}")
    lines = raw.decode("utf-8", errors="strict").splitlines()
    if check_pin:
        expected_sha, expected_count = CURATED_ENGLISH_PIN
        require(digest == expected_sha, f"curated English TSV SHA-256 mismatch: got {digest}")
        require(len(lines) == expected_count, f"curated English TSV row count mismatch: got {len(lines)}")
    rows: list[tuple[str, str, int, str]] = []
    seen_codes: set[str] = set()
    for line in lines:
        cols = line.split("\t")
        require(len(cols) == 4, f"invalid curated English TSV row: {line!r}")
        disp, code, weight_s, cat = cols
        require(WORD_RE.fullmatch(disp) is not None, f"curated English word fails ^[A-Za-z]{{4,28}}$: {disp!r}")
        require(code == disp.lower(), f"curated English code must be lowercase display word: {disp!r} vs {code!r}")
        require(re.fullmatch(r"[0-9]{1,4}", weight_s) is not None and 1 <= int(weight_s) <= 2000,
                f"curated English weight out of range: {line!r}")
        require(cat in ALLOWED_CATEGORIES, f"unknown curated English category: {cat!r}")
        require(code not in seen_codes, f"duplicate curated English code: {code!r}")
        seen_codes.add(code)
        rows.append((disp, code, int(weight_s), cat))
    return rows, digest


def verify_lock_and_licenses(repo_root: Path = ROOT) -> dict[str, Any]:
    lock_path = repo_root / "installer" / "english_dict.lock.json"
    lock = load_json_strict(lock_path)
    validate_lock_schema(lock)

    lic = lock["licenses"][0]
    lic_path = repo_root / lic["repo_path"]
    raw_lic = read_stable(lic_path, 256 * 1024, lic["size"])
    require(git_blob_sha1(raw_lic) == lic["git_blob_sha1"], "SCOWL license git-blob SHA-1 mismatch")
    require(sha256_bytes(raw_lic) == lic["sha256"], "SCOWL license SHA-256 mismatch")

    curated_path = repo_root / "data" / "dicts" / "curated" / "english_modern.tsv"
    curated_rows, curated_sha = load_curated_english(curated_path, check_pin=True)

    return {
        "schema_version": SCHEMA_VERSION,
        "scope": lock["scope"],
        "production_release_ready": False,
        "lock_sha256": sha256_bytes(read_stable(lock_path, MAX_LOCK_BYTES)),
        "upstream_repo": lock["upstream_source"]["repo"],
        "upstream_commit": lock["upstream_source"]["commit"],
        "min_word_length": MIN_WORD_LEN,
        "max_scowl_level": MAX_SCOWL_LEVEL,
        "curated_english_count": len(curated_rows),
        "curated_english_sha256": curated_sha,
        "license_sha256": lic["sha256"],
    }


def _display_case_rank(word: str) -> int:
    """Prefer lowercase over TitleCase over mixed/ALLCAPS when SCOWL has ties."""
    if word.islower():
        return 0
    if word[0].isupper() and word[1:].islower():
        return 1
    return 2


def parse_scowl_esdb_file(path: Path, max_level: int = MAX_SCOWL_LEVEL) -> dict[str, tuple[int, str]]:
    """Parse SCOWL ESDB v2 (`scowl-pre.txt` or `hacker`) into lower -> (min_level, display)."""
    text = read_stable(path, MAX_MEMBER_BYTES).decode("utf-8", errors="strict")
    best: dict[str, tuple[int, str]] = {}
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        m = ESDB_LINE_RE.match(line)
        if not m:
            continue
        lvl = int(m.group(1))
        if lvl > max_level:
            continue
        meta = m.group(2)
        if "[au" in meta.lower():
            continue
        parts = m.group(3).split(":")
        head_tokens = parts[0].strip().split()
        if not head_tokens:
            continue
        candidates = [head_tokens[0]]
        if len(parts) > 1:
            for infl in parts[1].replace(",", " ").split():
                cleaned = infl.rstrip("-?~!*")
                if any(ch in cleaned for ch in "/<[{"):
                    continue
                candidates.append(cleaned)
        for word in candidates:
            if not WORD_RE.fullmatch(word):
                continue
            low = word.lower()
            prev = best.get(low)
            if prev is None:
                best[low] = (lvl, word)
            else:
                plvl, pword = prev
                if lvl < plvl or (lvl == plvl and _display_case_rank(word) < _display_case_rank(pword)):
                    best[low] = (lvl, word)
    return best


def verify_upstream_dir(upstream_dir: Path, lock: dict[str, Any]) -> dict[str, dict[str, Any]]:
    upstream_dir = plain_directory(upstream_dir)
    verified: dict[str, dict[str, Any]] = {}
    for entry in lock["upstream_source"]["files"]:
        rel = entry["path"]
        local_name = Path(rel).name
        target = upstream_dir / local_name
        raw = read_stable(target, MAX_MEMBER_BYTES, entry["size"])
        require(git_blob_sha1(raw) == entry["git_blob_sha1"], f"SCOWL git-blob mismatch: {local_name}")
        require(sha256_bytes(raw) == entry["sha256"], f"SCOWL SHA-256 mismatch: {local_name}")
        verified[local_name] = {"size": len(raw), "sha256": entry["sha256"]}
    return verified


def fetch_pinned_scowl(lock: dict[str, Any], destination: Path) -> dict[str, Any]:
    """Fetch exact pinned SCOWL commit via git sparse/shallow checkout and verify dual hashes."""
    validate_lock_schema(lock)
    destination = Path(destination).absolute()
    require(not destination.exists() and not destination.is_symlink(), f"destination already exists: {destination}")
    plain_directory(destination.parent)

    src = lock["upstream_source"]
    commit = src["commit"]
    url = src["url"]

    with tempfile.TemporaryDirectory(prefix=".hagemi-scowl-fetch-", dir=destination.parent) as tmp:
        repo_dir = Path(tmp) / "repo"
        repo_dir.mkdir()
        subprocess.run(["git", "init", "-q"], cwd=str(repo_dir), check=True)
        subprocess.run(["git", "config", "core.autocrlf", "false"], cwd=str(repo_dir), check=True)
        subprocess.run(["git", "remote", "add", "origin", url], cwd=str(repo_dir), check=True)
        subprocess.run(["git", "fetch", "--no-tags", "--depth", "1", "origin", commit],
                       cwd=str(repo_dir), check=True)
        subprocess.run(["git", "checkout", "-q", "--detach", "FETCH_HEAD"], cwd=str(repo_dir), check=True)
        actual_head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=str(repo_dir), text=True).strip()
        require(actual_head == commit, f"fetched commit mismatch: {actual_head} != {commit}")

        stage = Path(tmp) / "staged"
        stage.mkdir()
        for entry in src["files"]:
            rel = entry["path"]
            src_file = repo_dir / rel
            raw = read_stable(src_file, MAX_MEMBER_BYTES, entry["size"])
            require(git_blob_sha1(raw) == entry["git_blob_sha1"], f"fetched git-blob mismatch: {rel}")
            require(sha256_bytes(raw) == entry["sha256"], f"fetched SHA-256 mismatch: {rel}")
            (stage / Path(rel).name).write_bytes(raw)
        os.replace(stage, destination)

    verified = verify_upstream_dir(destination, lock)
    return {
        "destination": str(destination),
        "repo": src["repo"],
        "commit": commit,
        "files": verified,
    }


def render_english_schema_yaml() -> bytes:
    text = (
        "# Hagemi_IME English fallback dependency schema (GPL-3.0 glue over SCOWL ESDB)\n"
        "# encoding: utf-8\n"
        "\n"
        "schema:\n"
        f"  schema_id: {SCHEMA_ID}\n"
        "  name: Hagemi English\n"
        "  version: '0.1.0'\n"
        "\n"
        "engine:\n"
        "  translators:\n"
        "    - table_translator\n"
        "\n"
        "speller:\n"
        "  alphabet: zyxwvutsrqponmlkjihgfedcba\n"
        "\n"
        "translator:\n"
        f"  dictionary: {DICT_NAME}\n"
    )
    return text.encode("utf-8")


def build_english_dictionary(
    upstream_dir: Path,
    curated_tsv: Path,
    output_dir: Path,
    lock: dict[str, Any],
    *,
    verify_upstream_pins: bool = True,
    check_curated_pin: bool = True,
) -> dict[str, Any]:
    """Deterministically compile `hagemi_english.{dict,schema}.yaml` (all words len >= 4)."""
    validate_lock_schema(lock)
    upstream_dir = plain_directory(Path(upstream_dir))
    output_dir = Path(output_dir).absolute()
    require(not output_dir.exists() and not output_dir.is_symlink(), f"output dir already exists: {output_dir}")
    plain_directory(output_dir.parent)

    if verify_upstream_pins:
        verify_upstream_dir(upstream_dir, lock)

    words = parse_scowl_esdb_file(upstream_dir / "scowl-pre.txt", lock["max_scowl_level"])
    hacker_words = parse_scowl_esdb_file(upstream_dir / "hacker", lock["max_scowl_level"])
    for code, (lvl, disp) in hacker_words.items():
        prev = words.get(code)
        if prev is None or lvl < prev[0] or (lvl == prev[0] and _display_case_rank(disp) < _display_case_rank(prev[1])):
            words[code] = (lvl, disp)

    # Convert SCOWL levels to numeric weights; then overlay curated modern tech/brand entries.
    final_entries: dict[str, tuple[str, int]] = {
        code: (disp, TIER_WEIGHT.get(lvl, 50))
        for code, (lvl, disp) in words.items()
    }

    curated_rows, curated_sha = load_curated_english(curated_tsv, check_pin=check_curated_pin)
    for disp, code, weight, _cat in curated_rows:
        final_entries[code] = (disp, weight)

    require(len(final_entries) > 0, "English dictionary cannot be empty")
    for code, (disp, _weight) in final_entries.items():
        require(len(code) >= MIN_WORD_LEN and len(disp) >= MIN_WORD_LEN,
                f"word shorter than {MIN_WORD_LEN} leaked: {disp!r}")
        require(WORD_RE.fullmatch(disp) is not None and code == disp.lower(),
                f"invalid English entry: {disp!r} -> {code!r}")

    header = (
        "# Hagemi_IME English dictionary (SCOWL ESDB <=60 + curated modern tech, length >= 4)\n"
        "# Upstream SCOWL ESDB copyright: see licenses/SCOWL_ESDB_LICENSE.txt\n"
        "---\n"
        f"name: {DICT_NAME}\n"
        "version: '0.1.0'\n"
        "sort: by_weight\n"
        "use_preset_vocabulary: false\n"
        "...\n"
    )
    body = "".join(
        f"{disp}\t{code}\t{weight}\n"
        for code, (disp, weight) in sorted(final_entries.items())
    )
    dict_bytes = (header + body).encode("utf-8")
    schema_bytes = render_english_schema_yaml()

    output_dir.mkdir(exist_ok=False)
    dict_path = output_dir / f"{DICT_NAME}.dict.yaml"
    schema_path = output_dir / f"{SCHEMA_ID}.schema.yaml"
    dict_path.write_bytes(dict_bytes)
    schema_path.write_bytes(schema_bytes)

    return {
        "schema_version": SCHEMA_VERSION,
        "scope": "english_dictionary_build",
        "production_release_ready": False,
        "dict_name": DICT_NAME,
        "schema_id": SCHEMA_ID,
        "min_word_length": MIN_WORD_LEN,
        "word_count": len(final_entries),
        "curated_count": len(curated_rows),
        "curated_sha256": curated_sha,
        "dict_bytes": len(dict_bytes),
        "dict_sha256": sha256_bytes(dict_bytes),
        "schema_sha256": sha256_bytes(schema_bytes),
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--verify-lock", action="store_true",
                      help="Verify english_dict.lock.json, SCOWL license text, and curated English TSV offline")
    mode.add_argument("--fetch-upstream", type=Path,
                      help="Fetch and verify pinned SCOWL ESDB files into a new directory")
    mode.add_argument("--build", action="store_true",
                      help="Build deterministic hagemi_english.{dict,schema}.yaml into a new output directory")
    parser.add_argument("--upstream-dir", type=Path, help="Verified SCOWL upstream directory for --build")
    parser.add_argument("--curated-tsv", type=Path, default=CURATED_ENGLISH_PATH,
                        help="Reviewed curated modern English TSV")
    parser.add_argument("--output-dir", type=Path, help="New output directory for --build")
    args = parser.parse_args(argv)

    try:
        if args.verify_lock:
            report = verify_lock_and_licenses(ROOT)
        elif args.fetch_upstream is not None:
            verify_lock_and_licenses(ROOT)
            lock = load_json_strict(LOCK_PATH)
            report = fetch_pinned_scowl(lock, args.fetch_upstream)
        else:
            require(args.upstream_dir is not None and args.output_dir is not None,
                    "--build requires --upstream-dir and --output-dir")
            verify_lock_and_licenses(ROOT)
            lock = load_json_strict(LOCK_PATH)
            report = build_english_dictionary(args.upstream_dir, args.curated_tsv, args.output_dir, lock)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 2

    sys.stdout.write(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
