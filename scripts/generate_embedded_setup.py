#!/usr/bin/env python3
"""Generate exact native setup resources for independently pinned preview bytes.

This is a build input generator, not an installer or release publisher.
"""
from __future__ import annotations
import argparse
from pathlib import Path
import re
import build_real_nsis_payload as payload

BASE_ID = 1000
MANIFEST_ID = 100
FIRST_RUN_MANIFEST = "0a164bde73159f73f14b14b343135afeef69c85235a8947190c6c95931abbbad"
FIRST_RUN_MODULES = frozenset(
    "x64/first_run/" + name for name in (
        "initialize_rime_defaults.ps1", "ensure_user_tip.ps1",
        "enable_user_tip_targeted.ps1", "user_tip_targeted_windows.ps1",
    )
)

def verified_profile(records: list[dict], first_run: bool) -> None:
    paths = {r["target_path"] for r in records}
    if not set(payload.RENAMES.values()) <= paths or set(payload.RENAMES) & paths:
        raise ValueError("fixed registered DLL pair required")
    if first_run:
        modules = {p for p in paths if p.startswith("x64/first_run/")}
        if len(records) != 89 or modules != FIRST_RUN_MODULES:
            raise ValueError("exact first-run four-module inventory required")
        payload.check_payload_counts([r for r in records if r["target_path"] not in FIRST_RUN_MODULES])
    else:
        payload.check_payload_counts(records)


def quote_rc(path: Path) -> str:
    # The output directory and source paths are validated by the existing
    # staging audit. For RC, use absolute slash paths, reject metacharacters.
    value = path.resolve(strict=True).as_posix()
    if any(c in value for c in ['"', '\n', '\r', '\x00']):
        raise ValueError("unsafe RC filename")
    return '"' + value.replace('\\', '/') + '"'

def emit(source: Path, destination: Path, *, first_run: bool = False) -> None:
    expected = FIRST_RUN_MANIFEST if first_run else payload.REGISTERED_MANIFEST
    raw, records = payload.read_manifest(source, expected)
    verified_profile(records, first_run)
    if payload.digest(raw) != expected:
        raise ValueError("unexpected registered manifest")
    destination.mkdir(parents=False, exist_ok=False)
    rows = []
    resources = [f'{MANIFEST_ID} RCDATA {quote_rc(source / "generation.manifest")}']
    for i, record in enumerate(records):
        path = record["target_path"]
        if not re.fullmatch(r"[A-Za-z0-9_./-]+", path):
            raise ValueError("invalid resource member path")
        ident = BASE_ID + i
        rows.append(f'  {{{ident}, "{path}", {record["size_bytes"]}ull, "{record["sha256"]}"}},')
        resources.append(f'{ident} RCDATA {quote_rc(source / path)}')
    header = [
        "#pragma once", "#include <array>", "#include <cstdint>",
        "#include <string_view>",
        "namespace hagemi::setup_embedded::generated {",
        "struct Entry{unsigned id;std::string_view path;std::uint64_t size;std::string_view sha;};",
        f'inline constexpr std::string_view manifest_digest="{expected}";',
        f"inline constexpr unsigned manifest_id={MANIFEST_ID};",
        f"inline constexpr std::array<Entry,{len(records)}> entries{{{{",
        *rows, "}};", "}", "",
    ]
    (destination / "payload_resources.hpp").write_text("\n".join(header),encoding="ascii",newline="\n")
    (destination / "payload.rc").write_text("\n".join(resources)+"\n",encoding="utf-8",newline="\n")
    print(f"Embedded setup resource table: {len(records)}/{89 if first_run else 85} plus manifest; digest {expected}")

def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--verified-payload",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--profile", choices=("historical", "first-run-candidate"), default="historical")
    args=parser.parse_args()
    emit(args.verified_payload,args.output,first_run=args.profile=="first-run-candidate")

if __name__ == "__main__":
    main()
