"""Read-only package/release metadata verification for draft publication retry."""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re


def sha256(path: pathlib.Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def bundle_names(commit: str) -> tuple[str, str]:
    if not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", commit):
        raise ValueError("Invalid exact commit SHA")
    return (f"HagemiIME-preview-{commit[:12]}-windows-x86-x64.zip",
            f"HagemiIME-source-{commit[:12]}.zip")


def write_checksums(directory: pathlib.Path, commit: str) -> None:
    entries = []
    for name in bundle_names(commit):
        path = directory / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size <= 0:
            raise ValueError("Invalid release asset: " + name)
        entries.append(f"{sha256(path)}  {name}\n")
    # Canonical ASCII/LF, independent of GNU sha256sum binary/text defaults.
    # Refuse to replace an existing manifest or symlink.
    with (directory / "SHA256SUMS.txt").open("xb") as stream:
        stream.write("".join(entries).encode("ascii"))


def expected_assets(directory: pathlib.Path, commit: str) -> dict[str, tuple[int, str]]:
    binary, source = bundle_names(commit)
    names = (binary, source, "SHA256SUMS.txt")
    expected = {}
    for name in names:
        path = directory / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size <= 0:
            raise ValueError("Invalid release asset: " + name)
        expected[name] = (path.stat().st_size, sha256(path))
    manifest = (directory / "SHA256SUMS.txt").read_bytes()
    exact = "".join(f"{expected[name][1]}  {name}\n" for name in (binary, source)).encode("ascii")
    if manifest != exact:
        raise ValueError("Unexpected checksum manifest names or digests")
    return expected


def find_release(pages: object, tag: str) -> dict | None:
    # gh api --paginate --slurp returns an array of pages; no result is
    # interpreted as absence only after a successful complete API call.
    if not isinstance(pages, list) or not pages or not all(isinstance(p, list) for p in pages):
        raise ValueError("Incomplete or invalid releases response")
    matches = []
    for page in pages:
        for item in page:
            if not isinstance(item, dict) or not isinstance(item.get("tag_name"), str):
                raise ValueError("Invalid release object")
            if item["tag_name"] == tag:
                matches.append(item)
    if len(matches) > 1:
        raise ValueError("Multiple matching releases; refusing to change anything")
    return matches[0] if matches else None


def verify_releases(pages: object, commit: str, expected: dict[str, tuple[int, str]]) -> list[str]:
    release = find_release(pages, f"hagemi-preview-{commit}")
    if release is None:
        return ["CREATE", *expected]
    if release.get("draft") is not True or release.get("prerelease") is not True:
        raise ValueError("Release is not an unpublished preview; leave unchanged")
    if release.get("target_commitish") != commit:
        raise ValueError("Existing release commit differs")
    assets = release.get("assets")
    if not isinstance(assets, list):
        raise ValueError("Invalid existing asset list")
    seen = set()
    for asset in assets:
        if not isinstance(asset, dict):
            raise ValueError("Invalid release asset object")
        name = asset.get("name")
        if not isinstance(name, str) or name in seen or name not in expected:
            raise ValueError("Unexpected or duplicate preexisting release asset")
        seen.add(name)
        size, digest = expected[name]
        if (asset.get("state") != "uploaded" or type(asset.get("size")) is not int or
                asset["size"] != size or asset.get("digest") != f"sha256:{digest}"):
            raise ValueError("Existing asset digest, state or size mismatch: " + name)
    return ["EXISTING", *(name for name in expected if name not in seen)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=pathlib.Path, required=True)
    parser.add_argument("--commit", required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--releases", type=pathlib.Path)
    mode.add_argument("--write-checksums", action="store_true")
    parser.add_argument("--require-complete", action="store_true")
    args = parser.parse_args()
    try:
        if args.write_checksums:
            if args.require_complete:
                raise ValueError("--require-complete requires --releases")
            write_checksums(args.directory, args.commit)
            expected_assets(args.directory, args.commit)
            return
        assets = expected_assets(args.directory, args.commit)
        state = verify_releases(json.loads(args.releases.read_text(encoding="utf-8")), args.commit, assets)
        if args.require_complete and state != ["EXISTING"]:
            raise ValueError("Release missing expected verified assets")
    except (ValueError, OSError) as exc:
        parser.exit(2, f"verification failed: {exc}\n")
    print("\n".join(state))


if __name__ == "__main__":
    main()
