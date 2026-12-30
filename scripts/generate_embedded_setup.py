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

LAUNCHER_EXTRAS = FIRST_RUN_MODULES | frozenset((
    "x64/first_run/enable_installed_tip.ps1", "x64/HagemiIME-FirstRun.exe",
))

def verified_profile(records: list[dict], first_run: bool, *, launcher_candidate: bool = False) -> None:
    paths = {r["target_path"] for r in records}
    if not set(payload.RENAMES.values()) <= paths or set(payload.RENAMES) & paths:
        raise ValueError("fixed registered DLL pair required")
    if launcher_candidate:
        if first_run or len(records) != 91 or not LAUNCHER_EXTRAS <= paths:
            raise ValueError("exact hosted first-run launcher inventory required")
        payload.check_payload_counts([r for r in records if r["target_path"] not in LAUNCHER_EXTRAS])
    elif first_run:
        modules = {p for p in paths if p.startswith("x64/first_run/")}
        if len(records) != 89 or modules != FIRST_RUN_MODULES:
            raise ValueError("exact first-run four-module inventory required")
        payload.check_payload_counts([r for r in records if r["target_path"] not in FIRST_RUN_MODULES])
    else:
        payload.check_payload_counts(records)


CURATED_SCHEMA = "x64/data/luna_pinyin.schema.yaml"
CURATED_PACK = "x64/data/hagemi_modern_curated.dict.yaml"
CURATED_PINS = {
    CURATED_SCHEMA: (2842, "bffe5927ffe6eb295ada3833c6bea74136c5f2ce8428a1d655658f69fc9ee2f0"),
    CURATED_PACK: (7066, "e5963640d819465237f63344caff1a9c56435ccb39bd45cdcb1d366624452f72"),
}

def verified_curated_profile(records: list[dict]) -> None:
    payload.serialize(records)
    rows = {r["target_path"]: (r["size_bytes"], r["sha256"]) for r in records}
    if len(records) != 92 or any(rows.get(k) != v for k, v in CURATED_PINS.items()):
        raise ValueError("exact curated dictionary resources required")
    verified_profile([r for r in records if r["target_path"] != CURATED_PACK],
                     False, launcher_candidate=True)

def quote_rc(path: Path) -> str:
    # The output directory and source paths are validated by the existing
    # staging audit. For RC, use absolute slash paths, reject metacharacters.
    value = path.resolve(strict=True).as_posix()
    if any(c in value for c in ['"', '\n', '\r', '\x00']):
        raise ValueError("unsafe RC filename")
    return '"' + value.replace('\\', '/') + '"'

def emit(source: Path, destination: Path, *, first_run: bool = False,
         launcher_manifest: str | None = None, owner_launcher_manifest: str | None = None, curated_manifest: str | None = None,
         curated_owner_manifest: str | None = None) -> None:
    owner_launcher_candidate = owner_launcher_manifest is not None
    hosted_launcher_candidate = launcher_manifest is not None
    launcher_candidate = hosted_launcher_candidate or owner_launcher_candidate
    curated_hosted = curated_manifest is not None
    curated_owner = curated_owner_manifest is not None
    curated_candidate = curated_hosted or curated_owner
    if sum((hosted_launcher_candidate, owner_launcher_candidate, curated_hosted, curated_owner)) > 1:
        raise ValueError("hosted and owner launcher resource profiles are mutually exclusive")
    selected = curated_owner_manifest if curated_owner else curated_manifest if curated_hosted else owner_launcher_manifest if owner_launcher_candidate else launcher_manifest
    if (launcher_candidate or curated_candidate) and (first_run or not re.fullmatch(r"[0-9a-f]{64}", selected)
                               or selected in {FIRST_RUN_MANIFEST, payload.REGISTERED_MANIFEST}):
        raise ValueError("explicit independently produced launcher manifest required")
    expected = selected if (launcher_candidate or curated_candidate) else FIRST_RUN_MANIFEST if first_run else payload.REGISTERED_MANIFEST
    raw, records = payload.read_manifest(source, expected)
    if curated_candidate:
        verified_curated_profile(records)
    else:
        verified_profile(records, first_run, launcher_candidate=launcher_candidate)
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
        f"inline constexpr bool hosted_launcher_candidate={str(hosted_launcher_candidate).lower()};",
        f"inline constexpr bool owner_launcher_candidate={str(owner_launcher_candidate).lower()};",
        *(["inline constexpr bool curated_hosted_candidate=true;"] if curated_hosted else []),
        *(["inline constexpr bool curated_owner_candidate=true;"] if curated_owner else []),
        f"inline constexpr unsigned manifest_id={MANIFEST_ID};",
        f"inline constexpr std::array<Entry,{len(records)}> entries{{{{",
        *rows, "}};", "}", "",
    ]
    (destination / "payload_resources.hpp").write_text("\n".join(header),encoding="ascii",newline="\n")
    (destination / "payload.rc").write_text("\n".join(resources)+"\n",encoding="utf-8",newline="\n")
    print(f"Embedded setup resource table: {len(records)}/{92 if curated_candidate else 91 if launcher_candidate else 89 if first_run else 85} plus manifest; digest {expected}")

def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--verified-payload",type=Path,required=True)
    parser.add_argument("--output",type=Path,required=True)
    parser.add_argument("--profile", choices=("historical", "first-run-candidate", "hosted-launcher-candidate", "owner-launcher-candidate", "curated-hosted-candidate", "curated-owner-candidate"), default="historical")
    parser.add_argument("--expected-launcher-manifest")
    parser.add_argument("--expected-owner-launcher-manifest")
    parser.add_argument("--expected-curated-manifest")
    parser.add_argument("--expected-curated-owner-manifest")
    args=parser.parse_args()
    if (args.profile == "curated-owner-candidate") != (args.expected_curated_owner_manifest is not None):
        parser.error("curated owner mode requires separately supplied exact digest")
    if (args.profile == "curated-hosted-candidate") != (args.expected_curated_manifest is not None):
        parser.error("curated hosted mode requires separately supplied exact digest")
    if (args.profile == "hosted-launcher-candidate") != (args.expected_launcher_manifest is not None):
        parser.error("hosted launcher mode requires a separately supplied exact manifest digest")
    if (args.profile == "owner-launcher-candidate") != (args.expected_owner_launcher_manifest is not None):
        parser.error("owner launcher mode requires a separately supplied exact manifest digest")
    emit(args.verified_payload,args.output,first_run=args.profile=="first-run-candidate",
         launcher_manifest=args.expected_launcher_manifest, owner_launcher_manifest=args.expected_owner_launcher_manifest, curated_manifest=args.expected_curated_manifest,
         curated_owner_manifest=args.expected_curated_owner_manifest)

if __name__ == "__main__":
    main()
