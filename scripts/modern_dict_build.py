#!/usr/bin/env python3
"""Offline, deterministic modern dictionary candidate builder (stdlib-only).

Baseline context:
- Production lock currently pins rime/rime-luna-pinyin @ f37b542c8cc41e79682e5e3040154ce6e3f17ff8
  (LGPL-3.0) with `use_preset_vocabulary: true` (NOT `pinyin_simp`).
- This tool is an isolated offline builder for synthetic / reviewed candidate lexicons ONLY.
- Never modifies runtime code, production lockfiles, real user data, or remote services.
- Never uses floating-point math for weights and never uses `assert` for validation.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
from typing import Any
import unicodedata

SCHEMA_VERSION = 1
MAX_MANIFEST_BYTES = 1 * 1024 * 1024
MAX_SOURCE_BYTES = 64 * 1024 * 1024
MAX_TOTAL_SOURCE_BYTES = 128 * 1024 * 1024
MAX_SOURCES = 64
MAX_FREQ = 10**12
CANDIDATE_DICT_FILENAME = "hagemi_modern_candidate.dict.yaml"
REPORT_FILENAME = "build_report.json"

ALLOWED_ROLES = frozenset({"base", "candidate"})
ALLOWED_CATEGORIES = frozenset({"base_common", "modern_general", "modern_tech", "modern_idiom"})
CATEGORY_WEIGHT_CAPS: dict[str, int] = {
    "base_common": 1_000_000,
    "modern_general": 500,
    "modern_tech": 450,
    "modern_idiom": 400,
}
FLOATING_REFS = frozenset({"main", "master", "latest", "head", "trunk", "develop", "dev", "nightly"})
UNKNOWN_ORIGINS = frozenset({"unknown", "unspecified", "tbd", "n/a", "none", "anonymous"})
COMMIT_SHA_RE = re.compile(r"^[0-9a-f]{40}(?:[0-9a-f]{24})?$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SOURCE_ID_RE = re.compile(r"^[A-Za-z0-9_.-]{1,80}$")
# Restrict to standard Mandarin syllables; v denotes ü.  This is syntax,
# not proof that a particular word has the supplied reading.
PINYIN_SYLLABLES = frozenset("""
a ai an ang ao ba bai ban bang bao bei ben beng bi bian biao bie bin bing bo bu
ca cai can cang cao ce cen ceng cha chai chan chang chao che chen cheng chi chong chou chu chua chuai chuan chuang chui chun chuo ci cong cou cu cuan cui cun cuo
da dai dan dang dao de dei den deng di dia dian diao die ding diu dong dou du duan dui dun duo
e ei en eng er fa fan fang fei fen feng fo fou fu ga gai gan gang gao ge gei gen geng gong gou gu gua guai guan guang gui gun guo
ha hai han hang hao he hei hen heng hong hou hu hua huai huan huang hui hun huo
ji jia jian jiang jiao jie jin jing jiong jiu ju juan jue jun ka kai kan kang kao ke kei ken keng kong kou ku kua kuai kuan kuang kui kun kuo
la lai lan lang lao le lei leng li lia lian liang liao lie lin ling liu lo long lou lu luan lun luo lv lve
ma mai man mang mao me mei men meng mi mian miao mie min ming miu mo mou mu
na nai nan nang nao ne nei nen neng ni nian niang niao nie nin ning niu nong nou nu nuan nuo nv nve
o ou pa pai pan pang pao pei pen peng pi pian piao pie pin ping po pou pu
qi qia qian qiang qiao qie qin qing qiong qiu qu quan que qun
ran rang rao re ren reng ri rong rou ru rua ruan rui run ruo
sa sai san sang sao se sen seng sha shai shan shang shao she shei shen sheng shi shou shu shua shuai shuan shuang shui shun shuo si song sou su suan sui sun suo
ta tai tan tang tao te teng ti tian tiao tie ting tong tou tu tuan tui tun tuo
wa wai wan wang wei wen weng wo wu
xi xia xian xiang xiao xie xin xing xiong xiu xu xuan xue xun
ya yan yang yao ye yi yin ying yo yong you yu yuan yue yun
za zai zan zang zao ze zei zen zeng zha zhai zhan zhang zhao zhe zhei zhen zheng zhi zhong zhou zhu zhua zhuai zhuan zhuang zhui zhun zhuo zi zong zou zu zuan zui zun zuo
""".split())
POLYPHONE_REVIEW_CHARS = frozenset("重长行发调数模解参度")
DISALLOWED_WORD_CHARS_RE = re.compile(r"[\s:#\"'\\`\[\]{},|>%@\x00-\x1f\x7f]")


class DictBuildError(ValueError):
    """Raised on any manifest, input integrity, security, or lexicon validation error."""


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for key, value in pairs:
        if key in out:
            raise DictBuildError(f"duplicate JSON key: {key!r}")
        out[key] = value
    return out


def _is_reparse_or_symlink(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(attrs & reparse_flag)


def _check_safe_directory(path: Path) -> Path:
    if ".." in path.parts:
        raise DictBuildError(f"directory path traversal forbidden: {path}")
    abs_path = path.absolute()
    for component in [*reversed(abs_path.parents), abs_path]:
        if not component.exists() and not component.is_symlink():
            raise DictBuildError(f"directory does not exist: {component}")
        if _is_reparse_or_symlink(component):
            raise DictBuildError(f"symlink/reparse point forbidden: {component}")
        if not component.is_dir():
            raise DictBuildError(f"not a directory: {component}")
    return abs_path


def _validate_relative_path(rel_path: Any) -> str:
    if not isinstance(rel_path, str) or not rel_path or len(rel_path) > 240:
        raise DictBuildError(f"invalid relative path: {rel_path!r}")
    if (
        rel_path.startswith("/")
        or rel_path.endswith("/")
        or "\\" in rel_path
        or ":" in rel_path
        or "\x00" in rel_path
    ):
        raise DictBuildError(f"unsafe relative path: {rel_path!r}")
    parts = rel_path.split("/")
    for part in parts:
        if (part in ("", ".", "..") or part.endswith(".") or part.endswith(" ")
                or re.fullmatch(r"(?i:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])", part.split(".")[0])):
            raise DictBuildError(f"unsafe path segment in {rel_path!r}")
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", part):
            raise DictBuildError(f"unsupported character in path: {rel_path!r}")
    return rel_path


def _read_verified_file(root: Path, rel_path: str, expected_sha256: str, expected_size: int) -> bytes:
    target = root / Path(*rel_path.split("/"))
    # Verify every intermediate directory under root is not a symlink/reparse point.
    cursor = root
    for part in rel_path.split("/")[:-1]:
        cursor = cursor / part
        if not cursor.exists() and not cursor.is_symlink():
            raise DictBuildError(f"missing parent directory: {cursor}")
        if _is_reparse_or_symlink(cursor) or not cursor.is_dir():
            raise DictBuildError(f"unsafe parent directory: {cursor}")
    if not target.exists() and not target.is_symlink():
        raise DictBuildError(f"missing input file: {rel_path}")
    if _is_reparse_or_symlink(target):
        raise DictBuildError(f"symlink/reparse input file forbidden: {rel_path}")
    st = target.lstat()
    if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1:
        raise DictBuildError(f"input file is not regular: {rel_path}")
    if not target.resolve().is_relative_to(root.resolve()):
        raise DictBuildError(f"input file escapes root: {rel_path}")
    if st.st_size > MAX_SOURCE_BYTES:
        raise DictBuildError(f"input file exceeds size bound: {rel_path}")

    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(target, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        if not stat.S_ISREG(opened.st_mode) or opened.st_nlink != 1 or not os.path.samestat(st, opened):
            raise DictBuildError("input identity changed or is not a single-link file")
        raw = stream.read(MAX_SOURCE_BYTES + 1)
    if len(raw) > MAX_SOURCE_BYTES:
        raise DictBuildError(f"input file grew beyond size bound: {rel_path}")
    if len(raw) != expected_size:
        raise DictBuildError(
            f"byte_size mismatch for {rel_path}: expected {expected_size}, got {len(raw)}"
        )
    actual_sha = hashlib.sha256(raw).hexdigest()
    if actual_sha != expected_sha256:
        raise DictBuildError(
            f"sha256 mismatch for {rel_path}: expected {expected_sha256}, got {actual_sha}"
        )
    return raw


def _validate_word(raw_word: str) -> str:
    if "\x00" in raw_word:
        raise DictBuildError(f"NUL byte in word: {raw_word!r}")
    word = unicodedata.normalize("NFC", raw_word)
    if not word or len(word) > 32:
        raise DictBuildError(f"invalid word length: {word!r}")
    if DISALLOWED_WORD_CHARS_RE.search(word):
        raise DictBuildError(f"disallowed character in word: {word!r}")
    for ch in word:
        cat = unicodedata.category(ch)
        if cat.startswith("C") or not (0x3400 <= ord(ch) <= 0x4DBF or 0x4E00 <= ord(ch) <= 0x9FFF or 0x20000 <= ord(ch) <= 0x2FA1F):
            raise DictBuildError(f"non-Han or control character in word: {word!r}")
    return word


def _validate_pinyin(raw_pinyin: str) -> str:
    if not raw_pinyin or raw_pinyin != raw_pinyin.strip():
        raise DictBuildError(f"invalid pinyin whitespace: {raw_pinyin!r}")
    syllables = raw_pinyin.split(" ")
    if not syllables or any(s not in PINYIN_SYLLABLES for s in syllables):
        raise DictBuildError(f"invalid toneless full pinyin: {raw_pinyin!r}")
    return " ".join(syllables)


def _parse_int_positive(raw_value: str, label: str) -> int:
    if not raw_value or len(raw_value) > 13 or not raw_value.isascii() or not raw_value.isdigit():
        raise DictBuildError(f"invalid positive integer {label}: {raw_value!r}")
    val = int(raw_value)
    if val <= 0 or val > MAX_FREQ:
        raise DictBuildError(f"{label} must be in range 1..MAX_FREQ: {val}")
    return val


def _parse_bool_token(raw_value: str) -> bool:
    norm = raw_value.strip().lower()
    if norm == "true":
        return True
    if norm == "false":
        return False
    raise DictBuildError(f"invalid boolean token: {raw_value!r}")


def _parse_lexicon_bytes(raw: bytes, source_id: str) -> list[tuple[str, str, int, bool]]:
    if raw.startswith(b"\xef\xbb\xbf"):
        raise DictBuildError(f"UTF-8 BOM rejected in {source_id}")
    if b"\r" in raw:
        raise DictBuildError(f"CRLF rejected in {source_id}; require LF")
    try:
        text = raw.decode("utf-8", errors="strict")
    except UnicodeDecodeError as exc:
        raise DictBuildError(f"invalid UTF-8 encoding in {source_id}: {exc}") from exc

    rows: list[tuple[str, str, int, bool]] = []
    for lineno, line in enumerate(text.split("\n"), start=1):
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) not in (3, 4):
            raise DictBuildError(f"{source_id}:{lineno}: expected 3 or 4 tab-separated columns")
        word = _validate_word(parts[0])
        pinyin = _validate_pinyin(parts[1])
        if len(pinyin.split(" ")) != len(word):
            raise DictBuildError(f"{source_id}:{lineno}: expected one syllable per character")
        freq = _parse_int_positive(parts[2], f"{source_id}:{lineno}:freq")
        polyphone_reviewed = _parse_bool_token(parts[3]) if len(parts) == 4 else False
        rows.append((word, pinyin, freq, polyphone_reviewed))
    return rows


def load_and_validate_manifest(
    manifest_path: Path,
    *,
    allow_synthetic: bool = False,
) -> dict[str, Any]:
    manifest_path = manifest_path.absolute()
    _check_safe_directory(manifest_path.parent)
    if _is_reparse_or_symlink(manifest_path) or not manifest_path.is_file():
        raise DictBuildError(f"invalid manifest file: {manifest_path}")
    st = manifest_path.lstat()
    if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1 or st.st_size > MAX_MANIFEST_BYTES:
        raise DictBuildError("invalid manifest file identity or size")
    with os.fdopen(os.open(manifest_path, os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)), "rb") as stream:
        opened = os.fstat(stream.fileno())
        if not stat.S_ISREG(opened.st_mode) or opened.st_nlink != 1 or not os.path.samestat(st, opened):
            raise DictBuildError("manifest identity changed")
        raw = stream.read(MAX_MANIFEST_BYTES + 1)
    if not raw or len(raw) > MAX_MANIFEST_BYTES:
        raise DictBuildError("manifest file empty or exceeds maximum bound")
    try:
        data = json.loads(
            raw.decode("utf-8", errors="strict"),
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=lambda c: (_ for _ in ()).throw(DictBuildError(f"invalid JSON constant: {c}")),
        )
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise DictBuildError(f"invalid manifest JSON: {exc}") from exc

    # JSON escape syntax can decode isolated UTF-16 surrogates. Reject
    # them before validating or emitting any files.
    try:
        json.dumps(data, ensure_ascii=False).encode("utf-8", errors="strict")
    except UnicodeError as exc:
        raise DictBuildError("manifest contains invalid Unicode") from exc

    if not isinstance(data, dict) or set(data) != {"schema_version", "sources"}:
        raise DictBuildError("manifest root must be a JSON object")
    if type(data.get("schema_version")) is not int or data["schema_version"] != SCHEMA_VERSION:
        raise DictBuildError(f"unsupported schema_version (expected {SCHEMA_VERSION})")
    sources = data.get("sources")
    if not isinstance(sources, list) or not sources or len(sources) > MAX_SOURCES:
        raise DictBuildError("manifest.sources must be a non-empty array")

    required_keys = {
        "source_id",
        "origin",
        "commit_sha",
        "path",
        "sha256",
        "byte_size",
        "category",
        "role",
        "license_status",
        "license_spdx",
        "license_reference",
        "upstream_caveats",
    }
    seen_ids: set[str] = set()
    seen_paths: set[str] = set()

    for idx, src in enumerate(sources):
        if not isinstance(src, dict):
            raise DictBuildError(f"sources[{idx}] must be an object")
        missing = sorted(required_keys - set(src))
        extra = sorted(set(src) - required_keys)
        if missing or extra:
            raise DictBuildError(f"sources[{idx}] invalid keys: missing={missing} extra={extra}")

        sid = src["source_id"]
        if not isinstance(sid, str) or not SOURCE_ID_RE.fullmatch(sid) or sid in seen_ids:
            raise DictBuildError(f"invalid or duplicate source_id: {sid!r}")
        seen_ids.add(sid)

        origin = src["origin"]
        if not isinstance(origin, str) or not origin.strip() or origin.strip().lower() in UNKNOWN_ORIGINS:
            raise DictBuildError(f"unknown or empty origin for {sid}: {origin!r}")

        commit_sha = src["commit_sha"]
        if not isinstance(commit_sha, str) or commit_sha.lower() in FLOATING_REFS or not COMMIT_SHA_RE.fullmatch(commit_sha):
            raise DictBuildError(f"floating or invalid commit_sha for {sid}: {commit_sha!r}")

        rel_path = _validate_relative_path(src["path"])
        if rel_path.casefold() in seen_paths:
            raise DictBuildError(f"duplicate source path in manifest: {rel_path!r}")
        seen_paths.add(rel_path.casefold())

        sha256 = src["sha256"]
        if not isinstance(sha256, str) or not SHA256_RE.fullmatch(sha256):
            raise DictBuildError(f"invalid sha256 for {sid}: {sha256!r}")

        byte_size = src["byte_size"]
        if type(byte_size) is not int or byte_size <= 0 or byte_size > MAX_SOURCE_BYTES:
            raise DictBuildError(f"invalid byte_size for {sid}: {byte_size!r}")

        category = src["category"]
        if not isinstance(category, str) or category not in ALLOWED_CATEGORIES:
            raise DictBuildError(f"unsupported category for {sid}: {category!r}")

        role = src["role"]
        if not isinstance(role, str) or role not in ALLOWED_ROLES:
            raise DictBuildError(f"unsupported role for {sid}: {role!r}")

        if (role == "base") != (category == "base_common"):
            raise DictBuildError(f"role/category mismatch for {sid}")
        lic = src["license_status"]
        allowed_lic = {"verified_authorized", "synthetic_fixture"} if allow_synthetic else {"verified_authorized"}
        if not isinstance(lic, str) or lic not in allowed_lic:
            raise DictBuildError(f"unauthorized or unverified license_status for {sid}: {lic!r}")

        if any(not isinstance(src[k], str) or not src[k].strip() or len(src[k]) > 4096
               for k in ("license_spdx", "license_reference", "upstream_caveats")):
            raise DictBuildError(f"missing license provenance metadata for {sid}")
        if lic == "verified_authorized" and (src["license_spdx"] not in {"MIT", "Apache-2.0", "CC-BY-4.0", "CC-BY-3.0", "LGPL-3.0-only", "LGPL-3.0-or-later", "BSD-2-Clause", "BSD-3-Clause"}
                or not src["license_reference"].startswith("https://")):
            raise DictBuildError(f"unsupported license metadata for {sid}")
    if sum(src["byte_size"] for src in sources) > MAX_TOTAL_SOURCE_BYTES:
        raise DictBuildError("total input size exceeds bound")
    return data


def _normalize_candidate_weight(raw_freq: int, category: str, base_min_by_cat: dict[str, int]) -> int:
    """Pure integer deterministic weight normalization with strict ceiling below base words."""
    cat_cap = CATEGORY_WEIGHT_CAPS[category]
    ceiling = cat_cap
    # Ensure candidate words can NEVER exceed the lowest base common word weight.
    global_base_min = base_min_by_cat.get("base_common")
    if global_base_min is None or global_base_min <= 1:
        raise DictBuildError("a nonempty base with minimum weight >= 2 is required")
    if global_base_min > 1:
        ceiling = min(ceiling, global_base_min - 1)
    cat_base_min = base_min_by_cat.get(category)
    if cat_base_min is not None and cat_base_min > 1:
        ceiling = min(ceiling, cat_base_min - 1)
    # Deterministic integer clamp (zero floating-point drift).
    return max(1, min(raw_freq, ceiling))


def build_modern_dict(
    *,
    manifest_path: Path,
    input_root: Path,
    output_dir: Path,
    allow_synthetic: bool = False,
) -> dict[str, Any]:
    """Validate manifest/inputs, deduplicate, block unreviewed polyphones, and emit deterministic output."""
    safe_input_root = _check_safe_directory(input_root)
    manifest = load_and_validate_manifest(manifest_path, allow_synthetic=allow_synthetic)

    # Read and parse all verified sources first (base before candidate).
    base_records: dict[tuple[str, str], dict[str, Any]] = {}
    base_min_by_cat: dict[str, int] = {}
    candidate_raw: list[dict[str, Any]] = []
    word_readings: dict[str, set[str]] = {}

    for src in sorted(manifest["sources"], key=lambda s: (0 if s["role"] == "base" else 1, s["source_id"])):
        raw = _read_verified_file(safe_input_root, src["path"], src["sha256"], src["byte_size"])
        parsed_rows = _parse_lexicon_bytes(raw, src["source_id"])
        for word, pinyin, freq, poly_reviewed in parsed_rows:
            word_readings.setdefault(word, set()).add(pinyin)
            key = (word, pinyin)
            if src["role"] == "base":
                if key not in base_records:
                    base_records[key] = {
                        "word": word,
                        "pinyin": pinyin,
                        "weight": freq,
                        "category": src["category"],
                        "source_id": src["source_id"],
                    }
                prev_min = base_min_by_cat.get(src["category"])
                base_min_by_cat[src["category"]] = freq if prev_min is None else min(prev_min, freq)
            else:
                candidate_raw.append(
                    {
                        "word": word,
                        "pinyin": pinyin,
                        "freq": freq,
                        "polyphone_reviewed": poly_reviewed,
                        "category": src["category"],
                        "source_id": src["source_id"],
                    }
                )

    if not base_records or base_min_by_cat.get("base_common", 0) <= 1:
        raise DictBuildError("a nonempty base with minimum weight >= 2 is required")

    accepted_candidates: dict[tuple[str, str], dict[str, Any]] = {}
    skipped_duplicates: list[dict[str, str]] = []
    blocked_polyphones: list[dict[str, Any]] = []

    for row in sorted(candidate_raw, key=lambda r: (r["word"], r["pinyin"], r["source_id"])):
        key = (row["word"], row["pinyin"])
        if key in base_records:
            skipped_duplicates.append(
                {"word": row["word"], "pinyin": row["pinyin"], "reason": "exists_in_base"}
            )
            continue
        if key in accepted_candidates:
            skipped_duplicates.append(
                {"word": row["word"], "pinyin": row["pinyin"], "reason": "duplicate_candidate"}
            )
            continue

        readings = sorted(word_readings.get(row["word"], set()))
        if (len(readings) > 1 or any(ch in POLYPHONE_REVIEW_CHARS for ch in row["word"])) and not row["polyphone_reviewed"]:
            blocked_polyphones.append(
                {
                    "word": row["word"],
                    "pinyin": row["pinyin"],
                    "all_readings": readings,
                    "source_id": row["source_id"],
                    "reason": "unreviewed_polyphone_conflict",
                }
            )
            continue

        weight = _normalize_candidate_weight(row["freq"], row["category"], base_min_by_cat)
        accepted_candidates[key] = {
            "word": row["word"],
            "pinyin": row["pinyin"],
            "weight": weight,
            "raw_freq": row["freq"],
            "category": row["category"],
            "source_id": row["source_id"],
        }

    # Render deterministic UTF-8 LF Rime .dict.yaml candidate file.
    sorted_entries = sorted(
        accepted_candidates.values(),
        key=lambda r: (-r["weight"], r["word"], r["pinyin"]),
    )
    yaml_lines = [
        "# Hagemi_IME isolated modern candidate dictionary (OFFLINE SYNTHETIC/REVIEWED TOOL OUTPUT)",
        "# NOT part of production lockfile. Production currently uses rime-luna-pinyin with use_preset_vocabulary: true.",
        "---",
        "name: hagemi_modern_candidate",
        'version: "0.1.0-offline"',
        "sort: by_weight",
        "use_preset_vocabulary: false",
        "...",
    ]
    for item in sorted_entries:
        yaml_lines.append(f"{item['word']}\t{item['pinyin']}\t{item['weight']}")
    yaml_bytes = ("\n".join(yaml_lines) + "\n").encode("utf-8")

    report = {
        "schema_version": SCHEMA_VERSION,
        "status": "pass",
        "allow_synthetic": allow_synthetic,
        "output_dict_file": CANDIDATE_DICT_FILENAME,
        "output_dict_sha256": hashlib.sha256(yaml_bytes).hexdigest(),
        "output_dict_bytes": len(yaml_bytes),
        "base_entry_count": len(base_records),
        "candidate_entry_count": len(sorted_entries),
        "skipped_duplicate_count": len(skipped_duplicates),
        "blocked_polyphone_count": len(blocked_polyphones),
        "skipped_duplicates": skipped_duplicates,
        "blocked_polyphones": blocked_polyphones,
        "source_license_status_is_caller_attestation_only": True,
        "sources": sorted(manifest["sources"], key=lambda s: s["source_id"]),
    }
    report_bytes = (json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n").encode("utf-8")
    output_dir = output_dir.absolute()
    # Never overwrite an existing directory or file. Only a fresh direct
    # child of an existing, validated directory is supported. This is an
    # offline tool for a private, non-concurrently-mutated working directory.
    safe_parent = _check_safe_directory(output_dir.parent)
    if output_dir.name in ("", ".", ".."):
        raise DictBuildError("invalid output directory")
    if safe_parent.resolve().is_relative_to(safe_input_root.resolve()):
        raise DictBuildError("output directory must be outside the input root")
    output_dir = safe_parent / output_dir.name
    output_dir.mkdir(exist_ok=False)
    _check_safe_directory(output_dir)
    dict_out = output_dir / CANDIDATE_DICT_FILENAME
    with dict_out.open("xb") as stream:
        stream.write(yaml_bytes)

    with (output_dir / REPORT_FILENAME).open("xb") as stream:
        stream.write(report_bytes)
    return report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--input-root", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument(
        "--allow-synthetic",
        action="store_true",
        help="Allow license_status=synthetic_fixture for offline self-tests only",
    )
    args = parser.parse_args(argv)
    try:
        report = build_modern_dict(
            manifest_path=args.manifest,
            input_root=args.input_root,
            output_dir=args.output_dir,
            allow_synthetic=args.allow_synthetic,
        )
    except (DictBuildError, OSError, ValueError, RecursionError) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 2
    sys.stdout.write(json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
