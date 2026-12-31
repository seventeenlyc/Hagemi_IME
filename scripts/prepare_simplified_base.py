#!/usr/bin/env python3
"""Offline verification, pinned upstream fetch, and staging for the native simplified Chinese Rime base candidate.

Slice 1 (`HAGEMI-IME-105-SIMP-BASE-CANDIDATE`):
- Pinned pure-compliance stack:
  - rime/rime-pinyin-simp (Apache-2.0)
  - rime/rime-essay-simp (LGPL-3.0)
  - lotem/rime-octagram-data master + hans zh-hans-t-essay-bgw.gram (LGPL-3.0)
  - rime/rime-prelude + rime/rime-stroke support files (LGPL-3.0, matching native-dependencies.lock.json)
  - Hagemi_IME reviewed 225-entry modern curated increment (GPL-3.0)
- Strictly fail-closed, stdlib-only, never touches legacy 68/91/92 production locks or real user profiles.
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

ROOT = Path(__file__).resolve().parents[1]
LOCK_PATH = ROOT / "installer" / "simplified_base.lock.json"
NATIVE_LOCK_PATH = ROOT / "native-dependencies.lock.json"

SCHEMA_VERSION = 1
MAX_MEMBER_BYTES = 64 * 1024 * 1024
MAX_TOTAL_BYTES = 128 * 1024 * 1024
MAX_LOCK_BYTES = 256 * 1024

ALLOWED_REPOS = frozenset({
    "rime/rime-pinyin-simp",
    "rime/rime-essay-simp",
    "lotem/rime-octagram-data",
    "rime/rime-prelude",
    "rime/rime-stroke",
})
ALLOWED_SPDX = frozenset({"Apache-2.0", "LGPL-3.0-only"})
HEX40_RE = re.compile(r"^[0-9a-f]{40}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
SAFE_DATA_FILENAME_RE = re.compile(r"^[A-Za-z0-9_.-]+\.(?:txt|yaml|gram)$")
WINDOWS_RESERVED_RE = re.compile(r"(?i:^(?:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$))")

SCHEMA_ID = "hagemi_pinyin_simp"
DICT_NAME = "hagemi_pinyin_simp"
PACK_NAME = "hagemi_modern_curated"
PACK_SOURCE = PACK_NAME + ".dict.yaml"
FUZZY_PRESET_FILENAME = "hagemi_fuzzy_pinyin.yaml"

CORRECTION_PROFILES = ("baseline", "smart", "smart_fuzzy", "smart_fuzzy_strict")

# Mathematically verified against all 410 Mandarin syllables (modern_dict_build.PINYIN_SYLLABLES):
# zero 1-syllable, zero 2-syllable, zero abbrev+syllable, zero syllable+abbrev, and zero curated-English collisions.
SMART_SAFE_ALGEBRA_RULES: tuple[str, ...] = (
    "derive/^([jqxln])iu$/$1ui/",
    "derive/^([gkhzcsrt]|[zcs]h)ui$/$1iu/",
    "derive/^([jqxln])ue$/$1eu/",
    "derive/^([jqx])iong$/$1oing/",
    "derive/^([bpmdtnljqx])iao$/$1ioa/",
    "derive/^([nl])ve$/$1ev/",
)

# Common fuzzy pinyin rules using `fuzz/` (kFuzzySpelling) rather than `derive/`:
# - Retroflex z/c/s <-> zh/ch/sh restricted to full syllables (`[aeiou]`) so initial abbrevs stay intact.
# - Front/back nasals en<->eng, in<->ing, and pure an<->ang (excluding ian/uan/yan/wan to prevent over-matching).
COMMON_FUZZY_ALGEBRA_RULES: tuple[str, ...] = (
    "fuzz/^([zcs])h([aeiou])/$1$2/",
    "fuzz/^([zcs])([aeiou])/$1h$2/",
    "fuzz/en$/eng/",
    "fuzz/eng$/en/",
    "fuzz/in$/ing/",
    "fuzz/ing$/in/",
    "fuzz/([^iuvyw])an$/$1ang/",
    "fuzz/([^iuvyw])ang$/$1an/",
    "fuzz/^an$/ang/",
    "fuzz/^ang$/an/",
)

# Optional regional dialect fuzzy rules shipped inside hagemi_fuzzy_pinyin.yaml for explicit user opt-in only.
DIALECT_FUZZY_ALGEBRA_RULES: tuple[str, ...] = (
    "fuzz/^n([aeiou])/l$1/",
    "fuzz/^l([aeiou])/n$1/",
    "fuzz/^f([aeiou])/h$1/",
    "fuzz/^h([aeiou])/f$1/",
    "fuzz/^r([aeiou])/l$1/",
    "fuzz/^l([aeiou])/r$1/",
    "fuzz/([iu])an$/$1ang/",
    "fuzz/([iu])ang$/$1an/",
)

CURATED_PINS: dict[str, tuple[str, int]] = {
    "modern_general.tsv": ("adf13f77932371a268941e2d6ea4ffde69927a93a6e5d110eebc7fff2e8dc83d", 90),
    "modern_tech.tsv": ("f4edb4d8e8ee403fb860eaa64ce8b8c4088f5b2e0acb5805dce74fe8724ee5c1", 135),
}
DEMOTIONS_FILENAME = "weight_demotions.tsv"
DEMOTIONS_PIN: tuple[str, int] = ("d20c99429bd770fc75411384f0c16dd50ea370ee630bb085328e43d791a8b073", 129)
ALLOWED_DEMOTION_CATEGORIES = frozenset({
    "chapter_noise",
    "web_noise",
    "variant_archaic",
    "geo_archaic",
    "fragment_noise",
    "archaic_rare",
    "polyphone_fix",
})

PRELUDE_DEFAULT_BLOB = "b8d53af25d9fbc088ee1d4b780b7e6fafe3e6aa9"
PRELUDE_DEFAULT_SIZE = 1932
ORIGINAL_SCHEMA_LIST_BLOCK = (
    b"schema_list:\n"
    b"  - schema: luna_pinyin\n"
    b"  - schema: bopomofo\n"
    b"  - schema: cangjie5\n"
    b"  - schema: quick5\n"
    b"  - schema: stroke\n"
    b"  - schema: terra_pinyin\n"
)
SIMPLIFIED_SCHEMA_LIST_BLOCK = (
    b"schema_list:\n"
    b"  - schema: hagemi_pinyin_simp\n"
    b"  - schema: stroke\n"
)
ORIGINAL_MENU_BLOCK = (
    b"menu:\n"
    b"  page_size: 5\n"
)
SIMPLIFIED_MENU_BLOCK = (
    b"menu:\n"
    b"  page_size: 9\n"
)
ORIGINAL_KEY_BINDER_BLOCK = (
    b"key_binder:\n"
    b"  bindings:\n"
    b"    __patch:\n"
    b"      - key_bindings:/emacs_editing\n"
    b"      - key_bindings:/paging_with_minus_equal\n"
    b"      - key_bindings:/paging_with_comma_period\n"
    b"      - key_bindings:/numbered_mode_switch\n"
)
SIMPLIFIED_KEY_BINDER_BLOCK = (
    b"key_binder:\n"
    b"  bindings:\n"
    b"    __patch:\n"
    b"      - key_bindings:/emacs_editing\n"
    b"      - key_bindings:/paging_with_minus_equal\n"
    b"      - key_bindings:/paging_with_comma_period\n"
    b"      - key_bindings:/numbered_mode_switch\n"
    b"      - key_bindings:/windows_compatible_mode_switch\n"
    b"      - __append:\n"
    b"          - { when: has_menu, accept: bracketleft, send: Page_Up }\n"
    b"          - { when: has_menu, accept: bracketright, send: Page_Down }\n"
)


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


def plain_file_stat(path: Path) -> os.stat_result:
    info = path.lstat()
    require(
        stat.S_ISREG(info.st_mode)
        and info.st_nlink == 1
        and not (getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)),
        f"unexpected or linked file: {path.name}",
    )
    return info


def _identity(info: os.stat_result) -> tuple[int, int, int, int]:
    return (info.st_dev, info.st_ino, info.st_size, info.st_nlink)


def _handle_version(info: os.stat_result) -> tuple[int, int, int, int, int, int]:
    return (*_identity(info), info.st_mtime_ns, info.st_ctime_ns)


def read_stable(path: Path, max_bytes: int, expected_size: int | None = None) -> bytes:
    path = Path(path)
    plain_directory(path.parent)
    before = plain_file_stat(path)
    require(0 < before.st_size <= max_bytes, f"file size out of bounds: {path.name}")
    if expected_size is not None:
        require(before.st_size == expected_size, f"file size mismatch: {path.name}")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        require(stat.S_ISREG(opened.st_mode) and _identity(opened) == _identity(before),
                f"file identity changed on open: {path.name}")
        raw = stream.read(before.st_size + 1)
        require(_handle_version(os.fstat(stream.fileno())) == _handle_version(opened),
                f"file mutated during read: {path.name}")
    plain_directory(path.parent)
    require(_identity(plain_file_stat(path)) == _identity(before) and len(raw) == before.st_size,
            f"file identity changed after read: {path.name}")
    return raw


def _validate_filename(name: Any) -> str:
    require(isinstance(name, str) and SAFE_DATA_FILENAME_RE.fullmatch(name) is not None,
            f"unsafe or unsupported filename: {name!r}")
    require(not name.endswith((".custom.yaml", ".recipe.yaml")) and name != "recipe.yaml",
            f"forbidden recipe file: {name!r}")
    require(not name.endswith(".") and WINDOWS_RESERVED_RE.match(name) is None,
            f"unsafe Windows filename: {name!r}")
    return name


def load_json_strict(path: Path, max_bytes: int = MAX_LOCK_BYTES) -> dict[str, Any]:
    raw = read_stable(path, max_bytes)
    try:
        data = json.loads(
            raw.decode("utf-8", errors="strict"),
            object_pairs_hook=_unique_object,
            parse_constant=_reject_constant,
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"invalid JSON in {path.name}: {exc}") from exc
    require(isinstance(data, dict), f"JSON root must be an object: {path.name}")
    return data


def validate_lock_schema(lock: dict[str, Any]) -> dict[str, Any]:
    required_root = {
        "schema_version",
        "scope",
        "production_release_ready",
        "complete_corresponding_source_verified",
        "max_member_bytes",
        "max_total_bytes",
        "grammar_model",
        "licenses",
        "upstream_recipes",
    }
    require(set(lock) == required_root, "unexpected simplified_base.lock.json root keys")
    require(type(lock["schema_version"]) is int and lock["schema_version"] == SCHEMA_VERSION,
            "unsupported simplified_base.lock.json schema_version")
    require(lock["scope"] == "simplified_base_candidate_only", "unexpected lock scope")
    require(lock["production_release_ready"] is False and lock["complete_corresponding_source_verified"] is False,
            "candidate lock must not claim production release readiness")
    require(type(lock["max_member_bytes"]) is int and lock["max_member_bytes"] == MAX_MEMBER_BYTES,
            "unexpected max_member_bytes (expected 64 MiB)")
    require(type(lock["max_total_bytes"]) is int and lock["max_total_bytes"] == MAX_TOTAL_BYTES,
            "unexpected max_total_bytes (expected 128 MiB)")

    gm = lock["grammar_model"]
    require(isinstance(gm, dict) and set(gm) == {
        "variant", "language", "file", "contextual_suggestions", "max_homophones", "max_homographs"
    }, "invalid grammar_model block")
    require(gm["variant"] == "hans" and gm["language"] == "zh-hans-t-essay-bgw"
            and gm["file"] == "zh-hans-t-essay-bgw.gram"
            and gm["contextual_suggestions"] is True
            and type(gm["max_homophones"]) is int and gm["max_homophones"] == 7
            and type(gm["max_homographs"]) is int and gm["max_homographs"] == 7,
            "unexpected grammar_model parameters")

    licenses = lock["licenses"]
    require(isinstance(licenses, dict) and set(licenses) == {"apache_2_0_pinyin_simp", "lgpl_3_0_rime_recipe"},
            "unexpected license key set")
    for lkey, lspec in licenses.items():
        require(isinstance(lspec, dict) and set(lspec) == {
            "spdx", "repo_path", "package_target", "size", "sha256", "git_blob_sha1",
            "upstream_repo", "upstream_commit", "upstream_path"
        }, f"invalid license spec: {lkey}")
        require(lspec["spdx"] in ALLOWED_SPDX, f"unsupported license SPDX: {lspec['spdx']!r}")
        require(lspec["upstream_repo"] in ALLOWED_REPOS, f"unsupported license upstream repo: {lspec['upstream_repo']!r}")
        require(isinstance(lspec["upstream_commit"], str) and HEX40_RE.fullmatch(lspec["upstream_commit"]) is not None,
                f"invalid license upstream commit: {lkey}")
        require(type(lspec["size"]) is int and 0 < lspec["size"] <= MAX_LOCK_BYTES, f"invalid license size: {lkey}")
        require(isinstance(lspec["sha256"], str) and HEX64_RE.fullmatch(lspec["sha256"]) is not None,
                f"invalid license sha256: {lkey}")
        require(isinstance(lspec["git_blob_sha1"], str) and HEX40_RE.fullmatch(lspec["git_blob_sha1"]) is not None,
                f"invalid license git_blob_sha1: {lkey}")

    recipes = lock["upstream_recipes"]
    require(isinstance(recipes, list) and len(recipes) == 6, "expected 6 pinned upstream recipes")
    seen_ids: set[str] = set()
    seen_files: set[str] = set()
    total_bytes = 0
    for rec in recipes:
        require(isinstance(rec, dict) and set(rec) == {
            "id", "role", "repo", "commit", "license_key", "license_file", "files"
        }, "invalid upstream recipe entry")
        rid = rec["id"]
        require(isinstance(rid, str) and re.fullmatch(r"[a-z0-9-]+", rid) is not None and rid not in seen_ids,
                f"invalid or duplicate recipe id: {rid!r}")
        seen_ids.add(rid)
        require(rec["repo"] in ALLOWED_REPOS, f"unapproved recipe repo: {rec['repo']!r}")
        require(isinstance(rec["commit"], str) and HEX40_RE.fullmatch(rec["commit"]) is not None,
                f"floating or invalid commit in {rid}")
        lkey = rec["license_key"]
        require(lkey in licenses, f"unknown license_key in {rid}: {lkey!r}")
        lf = rec["license_file"]
        lspec = licenses[lkey]
        require(isinstance(lf, dict) and set(lf) == {"name", "blob", "size"}
                and lf["name"] == "LICENSE"
                and lf["blob"] == lspec["git_blob_sha1"]
                and lf["size"] == lspec["size"],
                f"recipe license_file disagrees with license table in {rid}")
        files = rec["files"]
        require(isinstance(files, list) and len(files) > 0, f"empty files list in {rid}")
        for fentry in files:
            require(isinstance(fentry, dict) and set(fentry) == {"path", "blob", "size", "sha256"},
                    f"invalid file entry in {rid}")
            fname = _validate_filename(fentry["path"])
            key = fname.casefold()
            require(key not in seen_files, f"duplicate upstream data filename: {fname}")
            seen_files.add(key)
            require(isinstance(fentry["blob"], str) and HEX40_RE.fullmatch(fentry["blob"]) is not None,
                    f"invalid blob SHA-1 for {fname}")
            require(type(fentry["size"]) is int and 0 < fentry["size"] <= MAX_MEMBER_BYTES,
                    f"invalid or oversized upstream member: {fname}")
            require(isinstance(fentry["sha256"], str) and HEX64_RE.fullmatch(fentry["sha256"]) is not None,
                    f"invalid sha256 for {fname}")
            total_bytes += fentry["size"]

    require(total_bytes <= MAX_TOTAL_BYTES, "total upstream simplified assets exceed bound")
    required_files = {
        "pinyin_simp.dict.yaml",
        "pinyin_simp.schema.yaml",
        "essay-zh-hans.txt",
        "grammar.yaml",
        "zh-hans-t-essay-bgw.gram",
        "default.yaml",
        "key_bindings.yaml",
        "punctuation.yaml",
        "symbols.yaml",
        "stroke.dict.yaml",
        "stroke.schema.yaml",
    }
    require(seen_files == {f.casefold() for f in required_files},
            "pinned simplified upstream file inventory mismatch")
    return lock


def verify_lock_and_licenses(root: Path = ROOT) -> dict[str, Any]:
    """Offline fail-closed check of simplified_base.lock.json, local licenses, and shared native lock pins."""
    root = plain_directory(Path(root))
    lock_file = root / "installer" / "simplified_base.lock.json"
    lock_raw = read_stable(lock_file, MAX_LOCK_BYTES)
    lock = validate_lock_schema(
        json.loads(lock_raw.decode("utf-8", errors="strict"),
                   object_pairs_hook=_unique_object,
                   parse_constant=_reject_constant)
    )

    # Verify local license text files match exact pinned size, SHA-256, and Git blob SHA-1.
    verified_licenses: list[dict[str, Any]] = []
    for lkey, lspec in sorted(lock["licenses"].items()):
        rel = lspec["repo_path"]
        require(isinstance(rel, str) and not rel.startswith("/") and "\\" not in rel and ".." not in rel.split("/"),
                f"unsafe license repo_path: {rel!r}")
        raw = read_stable(root / rel, lspec["size"], lspec["size"])
        require(b"\0" not in raw and bool(raw.decode("utf-8", errors="strict").strip()),
                f"invalid license text bytes: {rel}")
        actual_sha = sha256_bytes(raw)
        actual_blob = git_blob_sha1(raw)
        require(actual_sha == lspec["sha256"] and actual_blob == lspec["git_blob_sha1"],
                f"license text digest mismatch: {rel}")
        verified_licenses.append({
            "key": lkey,
            "spdx": lspec["spdx"],
            "repo_path": rel,
            "package_target": lspec["package_target"],
            "size": len(raw),
            "sha256": actual_sha,
            "git_blob_sha1": actual_blob,
        })

    # Cross-check shared support recipes (rime-prelude, rime-stroke) against native-dependencies.lock.json.
    native_lock = load_json_strict(root / "native-dependencies.lock.json")
    native_by_repo = {r["repo"]: r for r in native_lock["rime_recipes"]}
    for rec in lock["upstream_recipes"]:
        if rec["repo"] in ("rime/rime-prelude", "rime/rime-stroke"):
            require(rec["repo"] in native_by_repo, f"missing shared recipe in native lock: {rec['repo']}")
            nrec = native_by_repo[rec["repo"]]
            require(rec["commit"] == nrec["commit"], f"shared support commit drift: {rec['repo']}")
            nfiles = {f["path"]: (f["blob"], f["size"]) for f in nrec["files"]}
            for fentry in rec["files"]:
                require(nfiles.get(fentry["path"]) == (fentry["blob"], fentry["size"]),
                        f"shared support file drift: {rec['repo']}/{fentry['path']}")

    return {
        "schema_version": SCHEMA_VERSION,
        "scope": lock["scope"],
        "lock_sha256": sha256_bytes(lock_raw),
        "production_release_ready": False,
        "complete_corresponding_source_verified": False,
        "max_member_bytes": lock["max_member_bytes"],
        "grammar_model": lock["grammar_model"],
        "verified_licenses": verified_licenses,
        "recipe_count": len(lock["upstream_recipes"]),
        "upstream_file_count": sum(len(r["files"]) for r in lock["upstream_recipes"]),
    }


def _git_env() -> dict[str, str]:
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("GIT_")}
    env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_TERMINAL_PROMPT="0")
    return env


def _run(args: list[str], *, env: dict[str, str] | None = None, stdout: Any = None, capture: bool = False) -> subprocess.CompletedProcess[Any]:
    return subprocess.run(
        args,
        check=True,
        env=env,
        stdout=subprocess.PIPE if capture else stdout,
        stderr=subprocess.PIPE if capture else None,
        text=capture,
    )


def fetch_pinned_simplified_recipes(lock: dict[str, Any], stage_dir: Path, destination_dir: Path) -> dict[str, Any]:
    """Fetch all 6 pinned upstream recipes via isolated bare git repos and verify blobs, sizes, and LICENSE."""
    validate_lock_schema(lock)
    stage_dir = plain_directory(Path(stage_dir))
    destination_dir = Path(destination_dir).absolute()
    require(not destination_dir.exists() and not destination_dir.is_symlink(),
            f"refusing existing upstream destination: {destination_dir}")
    plain_directory(destination_dir.parent)
    destination_dir.mkdir(exist_ok=False)
    plain_directory(destination_dir)

    env = _git_env()
    fetched: list[dict[str, Any]] = []
    for rec in lock["upstream_recipes"]:
        rid = rec["id"]
        repo = rec["repo"]
        commit = rec["commit"]
        git_dir = stage_dir / f"git-{rid}"
        require(not git_dir.exists(), f"stage git dir exists: {git_dir}")
        _run(["git", "init", "--bare", "--object-format=sha1", str(git_dir)], env=env)
        prefix = ["git", "--git-dir", str(git_dir)]
        _run(prefix + ["fetch", "--depth", "1", "--no-tags", "--no-recurse-submodules",
                       f"https://github.com/{repo}.git", commit], env=env)
        actual_commit = _run(prefix + ["rev-parse", "FETCH_HEAD^{commit}"], env=env, capture=True).stdout.strip()
        require(actual_commit == commit, f"upstream commit mismatch for {rid}: {actual_commit}")

        # Verify upstream LICENSE blob at exact commit as well.
        lf = rec["license_file"]
        actual_lic_blob = _run(prefix + ["rev-parse", f"{commit}:{lf['name']}"], env=env, capture=True).stdout.strip()
        require(actual_lic_blob == lf["blob"], f"upstream LICENSE blob mismatch for {rid}")
        actual_lic_size = int(_run(prefix + ["cat-file", "-s", actual_lic_blob], env=env, capture=True).stdout.strip())
        require(actual_lic_size == lf["size"], f"upstream LICENSE size mismatch for {rid}")

        for fentry in rec["files"]:
            fname = fentry["path"]
            blob = fentry["blob"]
            actual_blob = _run(prefix + ["rev-parse", f"{commit}:{fname}"], env=env, capture=True).stdout.strip()
            require(actual_blob == blob, f"upstream blob mismatch for {rid}/{fname}")
            target = destination_dir / fname
            require(not target.exists() and not target.is_symlink(), f"conflicting upstream output: {fname}")
            with target.open("xb") as out:
                _run(prefix + ["cat-file", "blob", blob], env=env, stdout=out)
            raw = read_stable(target, MAX_MEMBER_BYTES, fentry["size"])
            require(git_blob_sha1(raw) == blob, f"written blob mismatch for {fname}")
            actual_sha = sha256_bytes(raw)
            if "sha256" in fentry:
                require(actual_sha == fentry["sha256"], f"written sha256 mismatch for {fname}")
            fetched.append({"recipe": rid, "file": fname, "size": len(raw), "blob": blob, "sha256": actual_sha})

    return {"fetched_count": len(fetched), "files": fetched}


def verify_grammar_yaml(raw: bytes, grammar_model: dict[str, Any]) -> None:
    require(b"\0" not in raw, "NUL byte in grammar.yaml")
    text = raw.decode("utf-8", errors="strict")
    lines = text.splitlines()
    # Confirm the expected `hans:` block exists verbatim with pinned parameters.
    hans_idx = [i for i, line in enumerate(lines) if line.strip() == f"{grammar_model['variant']}:"]
    require(len(hans_idx) == 1, "missing unique hans block in grammar.yaml")
    block_lines: list[str] = []
    for line in lines[hans_idx[0] + 1:]:
        if line and not line.startswith(" "):
            break
        block_lines.append(line.strip())
    block = set(block_lines)
    require(f"language: {grammar_model['language']}" in block, "grammar.yaml missing expected language")
    require("translator/contextual_suggestions: true" in block, "grammar.yaml missing contextual_suggestions")
    require(f"translator/max_homophones: {grammar_model['max_homophones']}" in block, "grammar.yaml missing max_homophones")
    require(f"translator/max_homographs: {grammar_model['max_homographs']}" in block, "grammar.yaml missing max_homographs")


def verify_staged_upstream_dir(upstream_dir: Path, lock: dict[str, Any]) -> dict[str, dict[str, Any]]:
    """Fail-closed verification of all 11 pinned upstream files in a local directory."""
    validate_lock_schema(lock)
    upstream_dir = plain_directory(Path(upstream_dir))
    expected: dict[str, dict[str, Any]] = {}
    for rec in lock["upstream_recipes"]:
        for fentry in rec["files"]:
            expected[fentry["path"]] = fentry

    actual_names: set[str] = set()
    for entry in sorted(upstream_dir.iterdir()):
        plain_file_stat(entry)
        actual_names.add(entry.name)
    require(actual_names == set(expected),
            f"upstream directory mismatch: missing={sorted(set(expected) - actual_names)} extra={sorted(actual_names - set(expected))}")

    observed: dict[str, dict[str, Any]] = {}
    for fname, spec in sorted(expected.items()):
        raw = read_stable(upstream_dir / fname, MAX_MEMBER_BYTES, spec["size"])
        blob = git_blob_sha1(raw)
        require(blob == spec["blob"], f"upstream blob mismatch for {fname}")
        digest = sha256_bytes(raw)
        if "sha256" in spec:
            require(digest == spec["sha256"], f"upstream sha256 mismatch for {fname}")
        if fname == "grammar.yaml":
            verify_grammar_yaml(raw, lock["grammar_model"])
        observed[fname] = {"size": len(raw), "blob": blob, "sha256": digest}
    return observed


def parse_simplified_base_vocab(
    pinyin_simp_dict_bytes: bytes,
    essay_hans_bytes: bytes,
) -> tuple[set[str], dict[str, int]]:
    """Parse exact word sets from pinyin_simp.dict.yaml and word->weight map from essay-zh-hans.txt."""
    dict_lines = pinyin_simp_dict_bytes.decode("utf-8-sig", errors="strict").splitlines()
    end = [i for i, line in enumerate(dict_lines) if line.strip() == "..."]
    require(len(end) == 1, "unexpected pinyin_simp.dict.yaml header delimiter")
    require(any(line.strip() == "name: pinyin_simp" for line in dict_lines[:end[0]]),
            "unexpected pinyin_simp.dict.yaml name header")
    ps_words: set[str] = set()
    for line in dict_lines[end[0] + 1:]:
        if line and not line.startswith("#"):
            word = line.split("\t", 1)[0].strip()
            if word:
                ps_words.add(word)
    essay_weights: dict[str, int] = {}
    for line in essay_hans_bytes.decode("utf-8-sig", errors="strict").splitlines():
        if line and not line.startswith("#"):
            parts = line.split("\t")
            word = parts[0].strip()
            if word:
                wt = int(parts[1]) if len(parts) >= 2 and parts[1].strip().isdigit() else 0
                prev = essay_weights.get(word)
                essay_weights[word] = wt if prev is None else max(prev, wt)
    require(len(ps_words) > 0 and len(essay_weights) > 0, "empty simplified base vocabulary")
    return ps_words, essay_weights


def collect_simplified_base_words(pinyin_simp_dict_bytes: bytes, essay_hans_bytes: bytes) -> set[str]:
    """Collect exact existing simplified word texts from pinyin_simp.dict.yaml and essay-zh-hans.txt."""
    ps_words, essay_weights = parse_simplified_base_vocab(pinyin_simp_dict_bytes, essay_hans_bytes)
    return ps_words | set(essay_weights)


def load_weight_demotions(curated_dir: Path) -> tuple[list[tuple[str, str, int, str]], str]:
    """Load and strictly validate curated archaic/rare weight demotion overrides."""
    from modern_dict_build import PINYIN_SYLLABLES

    curated_dir = plain_directory(Path(curated_dir))
    expected_sha, expected_count = DEMOTIONS_PIN
    raw = read_stable(curated_dir / DEMOTIONS_FILENAME, 1024 * 1024)
    actual_sha = sha256_bytes(raw)
    require(actual_sha == expected_sha and raw.endswith(b"\n") and b"\r" not in raw and not raw.startswith(b"\xef\xbb\xbf"),
            f"demotions pin mismatch: {DEMOTIONS_FILENAME}")
    lines = raw.decode("utf-8", errors="strict").splitlines()
    require(len(lines) == expected_count, f"demotions row count mismatch: expected {expected_count}, got {len(lines)}")
    rows: list[tuple[str, str, int, str]] = []
    seen: set[str] = set()
    for line in lines:
        cols = line.split("\t")
        require(len(cols) == 4, f"invalid demotions column count: {line!r}")
        word, pinyin, weight_str, category = cols
        syllables = pinyin.split(" ")
        require(
            re.fullmatch(r"[\u4e00-\u9fff]{2,8}", word) is not None
            and len(syllables) == len(word)
            and all(s in PINYIN_SYLLABLES for s in syllables)
            and re.fullmatch(r"[0-9]{1,3}", weight_str) is not None
            and 1 <= int(weight_str) <= 100
            and category in ALLOWED_DEMOTION_CATEGORIES
            and word not in seen,
            f"invalid or duplicate demotion entry: {word!r}",
        )
        seen.add(word)
        rows.append((word, pinyin, int(weight_str), category))
    return rows, actual_sha


def validate_demotions_against_upstream(
    demotions: list[tuple[str, str, int, str]],
    ps_words: set[str],
    essay_weights: dict[str, int],
) -> None:
    """Guarantee every demotion cleanly overrides essay-zh-hans via EntryCollector::collection."""
    for word, _pinyin, weight, _cat in demotions:
        require(word not in ps_words, f"demotion word exists in pinyin_simp (cannot override via main table): {word}")
        require(word in essay_weights, f"demotion word absent from essay-zh-hans: {word}")
        require(weight < essay_weights[word],
                f"demotion weight {weight} is not strictly lower than essay-zh-hans weight {essay_weights[word]}: {word}")


def load_curated_entries(curated_dir: Path) -> list[tuple[str, str, int]]:
    curated_dir = plain_directory(Path(curated_dir))
    rows: list[tuple[str, str, int]] = []
    seen: set[str] = set()
    for fname, (expected_sha, expected_count) in CURATED_PINS.items():
        raw = read_stable(curated_dir / fname, 1024 * 1024)
        require(sha256_bytes(raw) == expected_sha and raw.endswith(b"\n") and b"\r" not in raw,
                f"curated pin mismatch: {fname}")
        lines = raw.decode("utf-8", errors="strict").splitlines()
        require(len(lines) == expected_count, f"curated row count mismatch: {fname}")
        for line in lines:
            cols = line.split("\t")
            require(len(cols) in (3, 4) and (len(cols) == 3 or cols[3] == "true"),
                    f"invalid curated columns in {fname}")
            word, pinyin, weight = cols[:3]
            require(
                re.fullmatch(r"[\u4e00-\u9fff]{2,8}", word) is not None
                and re.fullmatch(r"[a-z]+(?: [a-z]+)+", pinyin) is not None
                and len(pinyin.split()) == len(word)
                and re.fullmatch(r"[0-9]{1,3}", weight) is not None
                and 1 <= int(weight) <= 100
                and word not in seen,
                f"invalid or duplicate curated entry: {word!r}",
            )
            seen.add(word)
            rows.append((word, pinyin, int(weight)))
    require(len(rows) == 225, "expected 225 curated entries")
    return rows


def build_curated_pack_for_simplified(
    curated_rows: list[tuple[str, str, int]],
    existing_words: set[str],
) -> tuple[bytes, list[tuple[str, str, int]], list[str]]:
    included = [(w, p, n) for w, p, n in curated_rows if w not in existing_words]
    skipped = [w for w, _, _ in curated_rows if w in existing_words]
    require(len(included) > 0, "no curated entries remain after filtering")
    header = (
        "# Hagemi_IME curated modern increment for simplified base (GPL-3.0, candidate only)\n"
        "---\n"
        f"name: {PACK_NAME}\n"
        "version: '0.1.0-simp-candidate'\n"
        "sort: by_weight\n"
        "use_preset_vocabulary: false\n"
        "...\n"
    )
    body = "".join(f"{w}\t{p}\t{n}\n" for w, p, n in included)
    return (header + body).encode("utf-8"), included, skipped


def project_simplified_default_yaml(raw_default: bytes) -> bytes:
    require(len(raw_default) == PRELUDE_DEFAULT_SIZE and git_blob_sha1(raw_default) == PRELUDE_DEFAULT_BLOB,
            "pinned rime-prelude/default.yaml mismatch")
    require(raw_default.count(ORIGINAL_SCHEMA_LIST_BLOCK) == 1, "unexpected default.yaml schema_list block")
    require(raw_default.count(ORIGINAL_MENU_BLOCK) == 1, "unexpected default.yaml menu block")
    require(raw_default.count(ORIGINAL_KEY_BINDER_BLOCK) == 1, "unexpected default.yaml key_binder block")
    projected = raw_default.replace(ORIGINAL_SCHEMA_LIST_BLOCK, SIMPLIFIED_SCHEMA_LIST_BLOCK, 1)
    projected = projected.replace(ORIGINAL_MENU_BLOCK, SIMPLIFIED_MENU_BLOCK, 1)
    projected = projected.replace(ORIGINAL_KEY_BINDER_BLOCK, SIMPLIFIED_KEY_BINDER_BLOCK, 1)
    restored = (
        projected.replace(SIMPLIFIED_KEY_BINDER_BLOCK, ORIGINAL_KEY_BINDER_BLOCK, 1)
        .replace(SIMPLIFIED_MENU_BLOCK, ORIGINAL_MENU_BLOCK, 1)
        .replace(SIMPLIFIED_SCHEMA_LIST_BLOCK, ORIGINAL_SCHEMA_LIST_BLOCK, 1)
    )
    require(restored == raw_default, "default.yaml projection reversibility failure")
    return projected


def render_glue_dict_yaml(demotions: list[tuple[str, str, int, str]] = ()) -> bytes:
    header = (
        "# Hagemi_IME native simplified Chinese base dictionary (GPL-3.0 glue over pinned upstream assets)\n"
        "# Main-table demotion entries override essay-zh-hans weights via librime EntryCollector::collection\n"
        "# without modifying any upstream file.\n"
        "---\n"
        f"name: {DICT_NAME}\n"
        'version: "0.1.0-candidate"\n'
        "sort: by_weight\n"
        "use_preset_vocabulary: true\n"
        "vocabulary: essay-zh-hans\n"
        "import_tables:\n"
        "  - pinyin_simp\n"
        "...\n"
    )
    body = "".join(
        f"{word}\t{pinyin}\t{weight}\n"
        for word, pinyin, weight, _cat in sorted(demotions, key=lambda r: (r[0], r[1]))
    )
    return (header + body).encode("utf-8")


def render_fuzzy_preset_yaml() -> bytes:
    """Render standalone opt-in fuzzy pinyin & correction override presets (GPL-3.0)."""
    common_lines = "".join(f"  - {rule}\n" for rule in COMMON_FUZZY_ALGEBRA_RULES)
    dialect_lines = "".join(f"  - {rule}\n" for rule in DIALECT_FUZZY_ALGEBRA_RULES)
    common_patch_lines = "".join(f"    - {rule}\n" for rule in COMMON_FUZZY_ALGEBRA_RULES)
    dialect_patch_lines = "".join(f"    - {rule}\n" for rule in DIALECT_FUZZY_ALGEBRA_RULES)
    text = (
        "# Hagemi_IME opt-in fuzzy pinyin & smart-correction presets (GPL-3.0)\n"
        "# Users can include any patch block below in %APPDATA%\\HagemiIME\\Rime\\hagemi_pinyin_simp.custom.yaml:\n"
        "#\n"
        "#   patch:\n"
        "#     __include: hagemi_fuzzy_pinyin:/patch_common_fuzzy\n"
        "#\n"
        "# Or enable phrase-only fuzzy mode (blocks fuzzy single characters via strict_spelling):\n"
        "#\n"
        "#   patch:\n"
        "#     __include: hagemi_fuzzy_pinyin:/patch_common_fuzzy_strict\n"
        "#\n"
        "# encoding: utf-8\n"
        "\n"
        "common_fuzzy:\n"
        f"{common_lines}"
        "\n"
        "dialect_fuzzy:\n"
        f"{dialect_lines}"
        "\n"
        "patch_common_fuzzy:\n"
        "  speller/algebra/+:\n"
        f"{common_patch_lines}"
        "\n"
        "patch_common_fuzzy_strict:\n"
        "  translator/strict_spelling: true\n"
        "  speller/algebra/+:\n"
        f"{common_patch_lines}"
        "\n"
        "patch_dialect_fuzzy:\n"
        "  speller/algebra/+:\n"
        f"{dialect_patch_lines}"
        "\n"
        "patch_disable_correction:\n"
        "  translator/enable_correction: false\n"
    )
    return text.encode("utf-8")


def verify_smart_algebra_zero_collision(curated_english_tsv: Path | None = None) -> dict[str, Any]:
    """Prove every SMART_SAFE_ALGEBRA_RULES entry has zero collisions with valid pinyin, abbrevs, and curated English."""
    from modern_dict_build import PINYIN_SYLLABLES

    abbrevs = {s[0] for s in PINYIN_SYLLABLES} | {"zh", "ch", "sh"}
    two_syl = {a + b for a in PINYIN_SYLLABLES for b in PINYIN_SYLLABLES}
    abb_plus_syl = {a + b for a in abbrevs for b in PINYIN_SYLLABLES}
    syl_plus_abb = {a + b for a in PINYIN_SYLLABLES for b in abbrevs}
    forbidden = set(PINYIN_SYLLABLES) | two_syl | abb_plus_syl | syl_plus_abb

    english_codes: set[str] = set()
    en_path = curated_english_tsv or (ROOT / "data" / "dicts" / "curated" / "english_modern.tsv")
    if en_path.is_file():
        for line in read_stable(en_path, 1024 * 1024).decode("utf-8", errors="strict").splitlines():
            cols = line.split("\t")
            if len(cols) >= 2:
                english_codes.add(cols[1])

    generated_by_rule: dict[str, int] = {}
    for rule in SMART_SAFE_ALGEBRA_RULES:
        parts = rule.split("/")
        require(len(parts) == 4 and parts[0] == "derive" and parts[3] == "", f"invalid smart algebra rule: {rule!r}")
        pat = parts[1]
        rep = re.sub(r"\$([0-9]+)", r"\\\1", parts[2])
        rx = re.compile(pat)
        count = 0
        for syl in sorted(PINYIN_SYLLABLES):
            derived = rx.sub(rep, syl)
            if derived != syl:
                count += 1
                require(derived not in forbidden,
                        f"smart algebra collision: {rule!r} turned {syl!r} into forbidden {derived!r}")
                require(derived not in english_codes,
                        f"smart algebra English collision: {rule!r} turned {syl!r} into English {derived!r}")
        require(count > 0, f"dead smart algebra rule matched zero syllables: {rule!r}")
        generated_by_rule[rule] = count
    return {
        "syllable_count": len(PINYIN_SYLLABLES),
        "rule_count": len(SMART_SAFE_ALGEBRA_RULES),
        "total_derived_variants": sum(generated_by_rule.values()),
        "generated_by_rule": generated_by_rule,
    }


def render_glue_schema_yaml(
    grammar_model: dict[str, Any],
    *,
    include_pack: bool = False,
    include_english: bool = False,
    correction_profile: str = "baseline",
) -> bytes:
    require(correction_profile in CORRECTION_PROFILES,
            f"unsupported correction_profile: {correction_profile!r}")
    enable_correction = correction_profile != "baseline"
    include_common_fuzzy = correction_profile in ("smart_fuzzy", "smart_fuzzy_strict")
    strict_spelling = correction_profile == "smart_fuzzy_strict"

    packs_line = f"  packs: [{PACK_NAME}]\n" if include_pack else ""
    correction_line = "  enable_correction: true\n" if enable_correction else ""
    strict_spelling_line = "  strict_spelling: true\n" if strict_spelling else ""
    extra_algebra_lines = ""
    if enable_correction:
        extra_algebra_lines += "".join(f"    - {rule}\n" for rule in SMART_SAFE_ALGEBRA_RULES)
    if include_common_fuzzy:
        extra_algebra_lines += "".join(f"    - {rule}\n" for rule in COMMON_FUZZY_ALGEBRA_RULES)
    english_dep_line = "    - hagemi_english\n" if include_english else ""
    english_translator_line = "    - table_translator@english\n" if include_english else ""
    english_block = (
        "\n"
        "english:\n"
        "  dictionary: hagemi_english\n"
        "  enable_completion: false\n"
        "  enable_sentence: false\n"
        "  enable_user_dict: false\n"
        "  spelling_hints: 0\n"
        "  initial_quality: 0.5\n"
        if include_english
        else ""
    )
    text = (
        "# Hagemi_IME native simplified Chinese schema (GPL-3.0 glue over pinned upstream assets)\n"
        "# encoding: utf-8\n"
        "\n"
        "schema:\n"
        f"  schema_id: {SCHEMA_ID}\n"
        "  name: 哈基米简体拼音\n"
        "  version: '0.1.0-candidate'\n"
        "  author:\n"
        "    - Hagemi_IME\n"
        "  description: |\n"
        "    纯合规官方简体组合：rime-pinyin-simp (Apache-2.0) + rime-essay-simp (LGPL-3.0) + rime-octagram-data hans (LGPL-3.0)\n"
        "  dependencies:\n"
        "    - stroke\n"
        f"{english_dep_line}"
        "\n"
        "switches:\n"
        "  - name: ascii_mode\n"
        "    reset: 0\n"
        "    states: [ 中文, 西文 ]\n"
        "  - name: full_shape\n"
        "    states: [ 半角, 全角 ]\n"
        "  - name: ascii_punct\n"
        "    states: [ 。，, ．， ]\n"
        "\n"
        "engine:\n"
        "  processors:\n"
        "    - ascii_composer\n"
        "    - recognizer\n"
        "    - key_binder\n"
        "    - speller\n"
        "    - punctuator\n"
        "    - selector\n"
        "    - navigator\n"
        "    - express_editor\n"
        "  segmentors:\n"
        "    - ascii_segmentor\n"
        "    - matcher\n"
        "    - abc_segmentor\n"
        "    - punct_segmentor\n"
        "    - fallback_segmentor\n"
        "  translators:\n"
        "    - punct_translator\n"
        "    - script_translator\n"
        f"{english_translator_line}"
        "    - reverse_lookup_translator\n"
        "  filters:\n"
        "    - uniquifier\n"
        "\n"
        "speller:\n"
        "  alphabet: zyxwvutsrqponmlkjihgfedcba\n"
        "  delimiter: \" '\"\n"
        "  algebra:\n"
        "    - erase/^hm$/\n"
        "    - erase/^m$/\n"
        "    - erase/^n$/\n"
        "    - erase/^ng$/\n"
        "    - abbrev/^([a-z]).+$/$1/\n"
        "    - abbrev/^([zcs]h).+$/$1/\n"
        "    - derive/^([nl])ue$/$1ve/\n"
        "    - derive/^([jqxy])u/$1v/\n"
        "    - derive/un$/uen/\n"
        "    - derive/ui$/uei/\n"
        "    - derive/iu$/iou/\n"
        "    - derive/([aeiou])ng$/$1gn/\n"
        "    - derive/([dtngkhrzcs])o(u|ng)$/$1o/\n"
        "    - derive/ong$/on/\n"
        "    - derive/ao$/oa/\n"
        "    - derive/([iu])a(o|ng?)$/a$1$2/\n"
        f"{extra_algebra_lines}"
        "\n"
        "grammar:\n"
        f"  language: {grammar_model['language']}\n"
        "\n"
        "translator:\n"
        f"  dictionary: {DICT_NAME}\n"
        f"{packs_line}"
        f"{correction_line}"
        f"{strict_spelling_line}"
        f"  contextual_suggestions: {'true' if grammar_model['contextual_suggestions'] else 'false'}\n"
        f"  max_homophones: {grammar_model['max_homophones']}\n"
        f"  max_homographs: {grammar_model['max_homographs']}\n"
        "  preedit_format:\n"
        "    - xform/([nl])v/$1ü/\n"
        "    - xform/([nl])ue/$1üe/\n"
        "    - xform/([jqxy])v/$1u/\n"
        "\n"
        "reverse_lookup:\n"
        "  dictionary: stroke\n"
        "  enable_completion: true\n"
        "  prefix: \"u\"\n"
        "  suffix: \"'\"\n"
        "  tips: 〔笔画〕\n"
        "  preedit_format:\n"
        "    - xlit/hspnz/一丨丿丶乙/\n"
        "\n"
        "punctuator:\n"
        "  full_shape:\n"
        "    ' ': { commit: '　' }\n"
        "    ',': { commit: '，' }\n"
        "    '.': { commit: '。' }\n"
        "    '<': { commit: '《' }\n"
        "    '>': { commit: '》' }\n"
        "    '/': { commit: '／' }\n"
        "    '?': { commit: '？' }\n"
        "    ';': { commit: '；' }\n"
        "    ':': { commit: '：' }\n"
        "    \"'\": { pair: [ '‘', '’' ] }\n"
        "    '\"': { pair: [ '“', '”' ] }\n"
        "    '\\': { commit: '、' }\n"
        "    '|': { commit: '｜' }\n"
        "    '`': { commit: '｀' }\n"
        "    '~': { commit: '～' }\n"
        "    '!': { commit: '！' }\n"
        "    '@': { commit: '＠' }\n"
        "    '#': { commit: '＃' }\n"
        "    '$': { commit: '￥' }\n"
        "    '%': { commit: '％' }\n"
        "    '^': { commit: '……' }\n"
        "    '&': { commit: '＆' }\n"
        "    '*': { commit: '＊' }\n"
        "    '(': { commit: '（' }\n"
        "    ')': { commit: '）' }\n"
        "    '-': { commit: '－' }\n"
        "    '_': { commit: '——' }\n"
        "    '+': { commit: '＋' }\n"
        "    '=': { commit: '＝' }\n"
        "    '[': { commit: '【' }\n"
        "    ']': { commit: '】' }\n"
        "    '{': { commit: '｛' }\n"
        "    '}': { commit: '｝' }\n"
        "  half_shape:\n"
        "    ',': { commit: '，' }\n"
        "    '.': { commit: '。' }\n"
        "    '<': { commit: '《' }\n"
        "    '>': { commit: '》' }\n"
        "    '/': { commit: '/' }\n"
        "    '?': { commit: '？' }\n"
        "    ';': { commit: '；' }\n"
        "    ':': { commit: '：' }\n"
        "    \"'\": { pair: [ '‘', '’' ] }\n"
        "    '\"': { pair: [ '“', '”' ] }\n"
        "    '\\': { commit: '、' }\n"
        "    '|': { commit: '|' }\n"
        "    '`': { commit: '·' }\n"
        "    '~': { commit: '~' }\n"
        "    '!': { commit: '！' }\n"
        "    '@': { commit: '@' }\n"
        "    '#': { commit: '#' }\n"
        "    '$': { commit: '￥' }\n"
        "    '%': { commit: '%' }\n"
        "    '^': { commit: '……' }\n"
        "    '&': { commit: '&' }\n"
        "    '*': { commit: '*' }\n"
        "    '(': { commit: '（' }\n"
        "    ')': { commit: '）' }\n"
        "    '-': { commit: '-' }\n"
        "    '_': { commit: '——' }\n"
        "    '+': { commit: '+' }\n"
        "    '=': { commit: '=' }\n"
        "    '[': { commit: '【' }\n"
        "    ']': { commit: '】' }\n"
        "    '{': { commit: '{' }\n"
        "    '}': { commit: '}' }\n"
        "\n"
        "key_binder:\n"
        "  import_preset: default\n"
        "\n"
        "recognizer:\n"
        "  import_preset: default\n"
        "  patterns:\n"
        "    reverse_lookup: \"^u[hspnz]+'?$\"\n"
        f"{english_block}"
    )
    return text.encode("utf-8")


def stage_simplified_candidate(
    upstream_dir: Path,
    curated_dir: Path,
    output_dir: Path,
    lock: dict[str, Any],
    *,
    include_pack_in_schema: bool = False,
    include_english: bool = False,
    write_pack_file: bool = True,
    verify_upstream_pins: bool = True,
    demotions_override: list[tuple[str, str, int, str]] | None = None,
    correction_profile: str = "baseline",
    write_fuzzy_preset: bool | None = None,
) -> dict[str, Any]:
    """Assemble an isolated simplified Rime shared-data directory from verified inputs."""
    validate_lock_schema(lock)
    require(correction_profile in CORRECTION_PROFILES,
            f"unsupported correction_profile: {correction_profile!r}")
    emit_fuzzy_preset = (correction_profile != "baseline") if write_fuzzy_preset is None else bool(write_fuzzy_preset)
    upstream_dir = plain_directory(Path(upstream_dir))
    curated_dir = plain_directory(Path(curated_dir))
    output_dir = Path(output_dir).absolute()
    require(not output_dir.exists() and not output_dir.is_symlink(), f"candidate output already exists: {output_dir}")
    safe_parent = plain_directory(output_dir.parent)
    require(not safe_parent.resolve().is_relative_to(upstream_dir.resolve()),
            "output directory must be outside upstream directory")
    require(not safe_parent.resolve().is_relative_to(curated_dir.resolve()),
            "output directory must be outside curated directory")

    if verify_upstream_pins:
        upstream_verified = verify_staged_upstream_dir(upstream_dir, lock)
    else:
        # Synthetic test hook only: verify required files exist and grammar.yaml is valid.
        upstream_verified = {}
        for rec in lock["upstream_recipes"]:
            for fentry in rec["files"]:
                raw = read_stable(upstream_dir / fentry["path"], MAX_MEMBER_BYTES)
                if fentry["path"] == "grammar.yaml":
                    verify_grammar_yaml(raw, lock["grammar_model"])
                upstream_verified[fentry["path"]] = {
                    "size": len(raw),
                    "blob": git_blob_sha1(raw),
                    "sha256": sha256_bytes(raw),
                }

    dict_bytes = read_stable(upstream_dir / "pinyin_simp.dict.yaml", MAX_MEMBER_BYTES)
    essay_bytes = read_stable(upstream_dir / "essay-zh-hans.txt", MAX_MEMBER_BYTES)
    default_bytes = read_stable(upstream_dir / "default.yaml", MAX_MEMBER_BYTES)
    projected_default = project_simplified_default_yaml(default_bytes)

    curated_rows = load_curated_entries(curated_dir)
    ps_words, essay_weights = parse_simplified_base_vocab(dict_bytes, essay_bytes)
    base_words = ps_words | set(essay_weights)
    pack_bytes, included_rows, skipped_words = build_curated_pack_for_simplified(curated_rows, base_words)

    if demotions_override is not None:
        demotions = demotions_override
        demotions_sha = sha256_bytes(
            "".join(f"{w}\t{p}\t{n}\t{c}\n" for w, p, n, c in demotions).encode("utf-8")
        )
        validate_demotions_against_upstream(demotions, ps_words, essay_weights)
    else:
        demotions, demotions_sha = load_weight_demotions(curated_dir)
        if verify_upstream_pins:
            validate_demotions_against_upstream(demotions, ps_words, essay_weights)

    require({w for w, _, _, _ in demotions}.isdisjoint({w for w, _, _ in curated_rows}),
            "weight demotion overlaps curated modern word")

    glue_dict = render_glue_dict_yaml(demotions)
    glue_schema = render_glue_schema_yaml(
        lock["grammar_model"],
        include_pack=include_pack_in_schema,
        include_english=include_english,
        correction_profile=correction_profile,
    )
    fuzzy_preset_bytes = render_fuzzy_preset_yaml() if emit_fuzzy_preset else None

    output_dir.mkdir(exist_ok=False)
    plain_directory(output_dir)

    written: dict[str, tuple[int, str]] = {}

    def _write_exact(name: str, data: bytes) -> None:
        target = output_dir / name
        with target.open("xb") as dst:
            dst.write(data)
        check = read_stable(target, MAX_MEMBER_BYTES, len(data))
        digest = sha256_bytes(check)
        require(digest == sha256_bytes(data), f"readback digest mismatch: {name}")
        written[name] = (len(check), digest)

    # Copy all untouched upstream files byte-for-byte (except default.yaml which is projected).
    for fname in sorted(upstream_verified):
        if fname == "default.yaml":
            _write_exact("default.yaml", projected_default)
        else:
            src_path = upstream_dir / fname
            target = output_dir / fname
            expected_size = upstream_verified[fname]["size"]
            expected_sha = upstream_verified[fname]["sha256"]
            with src_path.open("rb") as src, target.open("xb") as dst:
                shutil.copyfileobj(src, dst)
            check = read_stable(target, MAX_MEMBER_BYTES, expected_size)
            actual_sha = sha256_bytes(check)
            require(actual_sha == expected_sha, f"copied upstream digest mismatch: {fname}")
            written[fname] = (len(check), actual_sha)

    _write_exact(f"{DICT_NAME}.dict.yaml", glue_dict)
    _write_exact(f"{SCHEMA_ID}.schema.yaml", glue_schema)
    if write_pack_file:
        _write_exact(PACK_SOURCE, pack_bytes)
    if fuzzy_preset_bytes is not None:
        _write_exact(FUZZY_PRESET_FILENAME, fuzzy_preset_bytes)

    actual_files = {p.name for p in output_dir.iterdir() if p.is_file()}
    require(actual_files == set(written), "staged simplified tree inventory mismatch")

    return {
        "schema_version": SCHEMA_VERSION,
        "scope": "simplified_base_candidate_staging",
        "production_ready": False,
        "schema_id": SCHEMA_ID,
        "dict_name": DICT_NAME,
        "grammar_language": lock["grammar_model"]["language"],
        "correction_profile": correction_profile,
        "include_pack_in_schema": include_pack_in_schema,
        "pack_written": write_pack_file,
        "fuzzy_preset_written": fuzzy_preset_bytes is not None,
        "fuzzy_preset_sha256": sha256_bytes(fuzzy_preset_bytes) if fuzzy_preset_bytes is not None else None,
        "curated_total": len(curated_rows),
        "curated_included": len(included_rows),
        "curated_exact_text_skipped": len(skipped_words),
        "skipped_words": skipped_words,
        "demotion_count": len(demotions),
        "demotions_sha256": demotions_sha,
        "pack_sha256": sha256_bytes(pack_bytes) if write_pack_file else None,
        "pack_bytes": len(pack_bytes) if write_pack_file else 0,
        "schema_sha256": written[f"{SCHEMA_ID}.schema.yaml"][1],
        "dict_sha256": written[f"{DICT_NAME}.dict.yaml"][1],
        "default_sha256": written["default.yaml"][1],
        "file_count": len(written),
        "files": [{"name": k, "size": v[0], "sha256": v[1]} for k, v in sorted(written.items())],
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--verify-lock", action="store_true",
                      help="Verify simplified_base.lock.json, license texts, and shared native lock pins offline")
    mode.add_argument("--fetch-upstream", type=Path,
                      help="Fetch and verify all 11 pinned upstream files into a new directory")
    mode.add_argument("--stage-candidate", action="store_true",
                      help="Stage an isolated simplified Rime shared-data tree from verified upstream + curated files")
    parser.add_argument("--upstream-dir", type=Path, help="Verified upstream directory for --stage-candidate")
    parser.add_argument("--curated-dir", type=Path, default=ROOT / "data" / "dicts" / "curated",
                        help="Reviewed curated TSV directory")
    parser.add_argument("--output-dir", type=Path, help="New destination directory for --stage-candidate")
    parser.add_argument("--include-pack-in-schema", action="store_true",
                        help="Declare translator/packs directly in hagemi_pinyin_simp.schema.yaml")
    parser.add_argument("--include-english", action="store_true",
                        help="Wire table_translator@english (hagemi_english, len>=4 fallback) into schema")
    parser.add_argument("--correction-profile", choices=CORRECTION_PROFILES, default="baseline",
                        help="Smart correction profile for hagemi_pinyin_simp.schema.yaml (default: baseline)")
    parser.add_argument("--write-fuzzy-preset", action="store_true",
                        help="Always emit standalone hagemi_fuzzy_pinyin.yaml preset alongside schema")
    parser.add_argument("--no-pack-file", action="store_true",
                        help="Do not write hagemi_modern_curated.dict.yaml into output-dir")
    args = parser.parse_args(argv)

    try:
        if args.verify_lock:
            report = verify_lock_and_licenses(ROOT)
        elif args.fetch_upstream is not None:
            verify_lock_and_licenses(ROOT)
            lock = load_json_strict(LOCK_PATH)
            with tempfile.TemporaryDirectory(prefix=".hagemi-simp-fetch-") as tmp:
                report = fetch_pinned_simplified_recipes(lock, Path(tmp), args.fetch_upstream)
        else:
            require(args.upstream_dir is not None and args.output_dir is not None,
                    "--stage-candidate requires --upstream-dir and --output-dir")
            verify_lock_and_licenses(ROOT)
            lock = load_json_strict(LOCK_PATH)
            report = stage_simplified_candidate(
                args.upstream_dir,
                args.curated_dir,
                args.output_dir,
                lock,
                include_pack_in_schema=args.include_pack_in_schema,
                include_english=args.include_english,
                write_pack_file=not args.no_pack_file,
                correction_profile=args.correction_profile,
                write_fuzzy_preset=True if args.write_fuzzy_preset else None,
            )
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 2

    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.stdout.write(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
