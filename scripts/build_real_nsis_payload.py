#!/usr/bin/env python3
"""Build-only real payload staging for the pinned hosted preview.

No installer invocation or registration. The produced script aborts during
initialization; no installation workflow is offered by this slice.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import re

import generate_generation_manifest as ggm
import prepare_installer_generation as pig
import installer_package_slice as ips
import verify_installer_license_payload as vilp

SOURCE_MANIFEST = "f817cea97354deefc1c8cd807838e8309626b7ad77ec2101b3044a9631196080"
REGISTERED_MANIFEST = "22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257"
RENAMES = {"x64/weaselx64.dll": "x64/HagemiIMEx64.dll",
           "x86/weasel.dll": "x86/HagemiIME.dll"}
NSI_NAME = "HagemiIME-EXPERIMENTAL-real-payload.nsi"
EXE_NAME = "HagemiIME-EXPERIMENTAL-real-payload.exe"

def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()

def serialize(records: list[dict]) -> bytes:
    return ggm.render({"status": "pass", "finding_count": 0, "findings": [],
                       "asset_count": len(records), "records": records})

def parse(raw: bytes, expected: str) -> list[dict]:
    if digest(raw) != expected or not raw.startswith(ggm.HEADER) or len(raw) > ggm.MAX_MANIFEST:
        raise ValueError("manifest digest/header/bound mismatch")
    records = []
    for line in raw[len(ggm.HEADER):].decode("ascii").splitlines():
        sha, size, path = line.split("\t")
        if not re.fullmatch(r"[1-9][0-9]{0,9}", size):
            raise ValueError("invalid member size")
        records.append({"target_path": path, "size_bytes": int(size), "sha256": sha})
    if serialize(records) != raw:
        raise ValueError("manifest not canonical")
    return records

def read_manifest(root: Path, expected: str) -> tuple[bytes, list[dict]]:
    ips._safe_root(root)
    raw = vilp.read_stable(root, ggm.MANIFEST, ggm.MAX_MANIFEST)
    records = parse(raw, expected)
    pig._verify_staging_root_exact(root, records, raw)
    return raw, records

def registration_layout(records: list[dict]) -> list[dict]:
    paths = {r["target_path"] for r in records}
    if not RENAMES.keys() <= paths or set(RENAMES.values()) & paths:
        raise ValueError("expected original DLL pair absent or colliding")
    result = [dict(r, target_path=RENAMES.get(r["target_path"], r["target_path"])) for r in records]
    serialize(result)  # validate exact canonical paths and case/directory conflicts
    return result

def check_payload_counts(records: list[dict]) -> None:
    paths = [r["target_path"] for r in records]
    pe = [p for p in paths if p.lower().endswith((".exe", ".dll")) and p.startswith(("x64/", "x86/"))]
    data = [p for p in paths if p.startswith("x64/data/") and not p.lower().endswith((".exe", ".dll"))]
    licenses = [p for p in paths if p.startswith("licenses/") and p.endswith(".txt")]
    if (len(paths), len(pe), len(data), len(licenses)) != (85, 11, 68, 6) or len(set(pe + data + licenses)) != 85:
        raise ValueError("real 85-member payload count mismatch")

def render_nsis(records: list[dict]) -> str:
    serialize(records)
    lines = [
        "; EXPERIMENTAL BUILD-ONLY ARTIFACT. Initialization ALWAYS aborts.",
        "Unicode true", 'Name "HagemiIME EXPERIMENTAL build-only"',
        f'OutFile "{EXE_NAME}"', "RequestExecutionLevel user",
        "SetCompressor /SOLID lzma", "SetOverwrite off",
        'InstallDir "$EXEDIR\\HagemiIME-experimental-payload"',
        "Function .onInit", "  SetErrorLevel 2", "  Abort", "FunctionEnd",
        'Section "VerifiedPayload"',
    ]
    paths = sorted([r["target_path"] for r in records] + [ggm.MANIFEST], key=str.lower)
    for rel in paths:
        if not ggm.valid(rel):
            raise ValueError("invalid literal payload path")
        parts = rel.split("/")
        target = "\\".join(parts)
        parent = "\\".join(parts[:-1])
        out = "$INSTDIR" + ("\\" + parent if parent else "")
        lines += [f'  SetOutPath "{out}"', f'  File "payload\\{target}"']
    lines += ["SectionEnd", ""]
    return "\n".join(lines)

def prepare(source: Path, destination: Path, *, source_digest: str = SOURCE_MANIFEST,
            target_digest: str = REGISTERED_MANIFEST, real: bool = True) -> dict:
    source, destination = source.absolute(), destination.absolute()
    ips._safe_root(destination.parent)
    if source == destination or source in destination.parents or destination in source.parents:
        raise ValueError("separate staging/package roots required")
    raw, original = read_manifest(source, source_digest)
    if real:
        check_payload_counts(original)
    records = registration_layout(original)
    output_manifest = serialize(records)
    if digest(output_manifest) != target_digest:
        raise ValueError("renamed registration-layout digest mismatch")
    destination.mkdir(exist_ok=False)
    payload = destination / "payload"
    payload.mkdir()
    for rec in original:
        rel = rec["target_path"]
        target = RENAMES.get(rel, rel)
        dst = payload / target
        # Re-read authenticated bytes and check again before each copy.
        pig._copy_verified_file(source / rel, dst, rec["size_bytes"], rec["sha256"])
    with (payload / ggm.MANIFEST).open("xb") as out:
        out.write(output_manifest)
    pig._verify_staging_root_exact(source, original, raw)
    pig._verify_staging_root_exact(payload, records, output_manifest)
    with (destination / NSI_NAME).open("x", encoding="utf-8", newline="\n") as out:
        out.write(render_nsis(records))
    return {"status": "pass", "source_manifest_sha256": source_digest,
            "packaged_manifest_sha256": target_digest, "asset_count": len(records),
            "experimental": True, "build_only": True, "installer_executed": False,
            "system_registered": False, "installable_claimed": False,
            "complete_distribution_verified": False, "corresponding_source_verified": False,
            "production_release_ready": False, "public_release_allowed": False}

def verify_packaged_tree(root: Path) -> dict:
    _, records = read_manifest(root.absolute(), REGISTERED_MANIFEST)
    check_payload_counts(records)
    if not set(RENAMES.values()) <= {r["target_path"] for r in records}:
        raise ValueError("renamed DLLs absent")
    return {"packaged_manifest_sha256": REGISTERED_MANIFEST, "asset_count": 85,
            "exact_packaged_tree_verified": True, "installer_executed": False}


EXPECTED_REPORT = {"status": "pass", "source_manifest_sha256": SOURCE_MANIFEST,
                   "packaged_manifest_sha256": REGISTERED_MANIFEST, "asset_count": 85,
                   "experimental": True, "build_only": True, "installer_executed": False,
                   "system_registered": False, "installable_claimed": False,
                   "complete_distribution_verified": False, "corresponding_source_verified": False,
                   "production_release_ready": False, "public_release_allowed": False}

def validate_report(raw: str) -> dict:
    report = json.loads(raw, object_pairs_hook=ggm.unique,
                        parse_constant=lambda _: (_ for _ in ()).throw(ValueError("invalid constant")))
    if not isinstance(report, dict) or set(report) != set(EXPECTED_REPORT):
        raise ValueError("unexpected build-only report fields")
    if any(type(report[key]) is not type(value) or report[key] != value
           for key, value in EXPECTED_REPORT.items()):
        raise ValueError("incorrect build-only report field or type")
    return report

def validate_archive_listing(listing: str, expected: set[str]) -> None:
    # 7-Zip technical listing has archive metadata followed by one separator
    # line and entries. Check every file record BEFORE extracting, so duplicate
    # names cannot be hidden by overwriting during extraction.
    lines = listing.splitlines()
    separator = [i for i, line in enumerate(lines) if line == "----------"]
    if len(separator) != 1:
        raise ValueError("missing or duplicate technical listing separator")
    entries = []
    path = None
    for line in lines[separator[0]+1:] + [""]:
        if not line.strip():
            if path is not None:
                entries.append(path)
            path = None
        elif line.startswith("Path = "):
            if path is not None:
                raise ValueError("duplicate path within archive member record")
            path = line[7:].replace("\\", "/")
        elif line == "Folder = +":
            raise ValueError("unexpected directory archive entry")
    if len(entries) != len(expected) or len({x.lower() for x in entries}) != len(entries):
        raise ValueError("archive member count or name collision")
    allowed = {f"$INSTDIR/{p}" for p in expected}
    if set(entries) not in (expected, allowed):
        raise ValueError("archive member inventory mismatch")

def verify_listing(root: Path, listing: str) -> dict:
    _, records = read_manifest(root.absolute(), REGISTERED_MANIFEST)
    check_payload_counts(records)
    expected = {r["target_path"] for r in records} | {ggm.MANIFEST}
    validate_archive_listing(listing, expected)
    return {"archive_listing_verified": True, "member_count": len(expected)}

def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="command", required=True)
    prep = sub.add_parser("prepare")
    prep.add_argument("source", type=Path)
    prep.add_argument("destination", type=Path)
    verify = sub.add_parser("verify-tree")
    verify.add_argument("root", type=Path)
    report_parser = sub.add_parser("validate-report")
    report_parser.add_argument("path", type=Path)
    listing_parser = sub.add_parser("verify-listing")
    listing_parser.add_argument("root", type=Path)
    listing_parser.add_argument("path", type=Path)
    args = p.parse_args()
    if args.command == "prepare":
        report = prepare(args.source, args.destination)
    elif args.command == "verify-tree":
        report = verify_packaged_tree(args.root)
    elif args.command == "validate-report":
        report = validate_report(args.path.read_text(encoding="utf-8-sig"))
    else:
        report = verify_listing(args.root, args.path.read_text(encoding="utf-8-sig"))
    print(json.dumps(report, sort_keys=True))

if __name__ == "__main__":
    main()
