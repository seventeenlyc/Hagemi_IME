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

def quote_rc(path: Path) -> str:
    # The output directory and source paths are validated by the existing
    # staging audit. For RC, use absolute slash paths, reject metacharacters.
    value = path.resolve(strict=True).as_posix()
    if any(c in value for c in ['"', '\n', '\r', '\x00']):
        raise ValueError("unsafe RC filename")
    return '"' + value.replace('\\', '/') + '"'

def emit(source: Path, destination: Path) -> None:
    raw, records = payload.read_manifest(source, payload.REGISTERED_MANIFEST)
    payload.check_payload_counts(records)
    if payload.digest(raw) != payload.REGISTERED_MANIFEST:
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
        f'inline constexpr std::string_view manifest_digest="{payload.REGISTERED_MANIFEST}";',
        f"inline constexpr unsigned manifest_id={MANIFEST_ID};",
        f"inline constexpr std::array<Entry,{len(records)}> entries{{{{",
        *rows, "}};", "}", "",
    ]
    (destination / "payload_resources.hpp").write_text("\n".join(header),encoding="ascii",newline="\n")
    (destination / "payload.rc").write_text("\n".join(resources)+"\n",encoding="utf-8",newline="\n")
    print(f"Embedded setup resource table: {len(records)}/85 plus manifest; digest {payload.REGISTERED_MANIFEST}")

def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--verified-payload",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    args=parser.parse_args()
    emit(args.verified_payload,args.output)

if __name__ == "__main__":
    main()
