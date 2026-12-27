"""Read-only package/release metadata verification for draft publication retry."""
from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import subprocess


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


def verify_remote_tag(remote: str, commit: str) -> None:
    # GitHub's target_commitish only controls creation of a missing tag.
    ref = f"refs/tags/hagemi-preview-{commit}"
    peeled_ref = ref + "^{}"
    try:
        result = subprocess.run(
            ["git", "ls-remote", "--exit-code", "--tags", "--", remote, ref, peeled_ref],
            capture_output=True, text=True, timeout=30,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise ValueError("Could not read the remote preview tag") from exc
    if result.returncode == 2 and not result.stdout:
        return  # A new draft may legitimately have no Git tag yet.
    if result.returncode != 0:
        raise ValueError("Could not read the remote preview tag")

    refs = {}
    for line in result.stdout.splitlines():
        oid, _, name = line.partition("\t")
        if (name not in (ref, peeled_ref) or name in refs
                or not re.fullmatch(rf"[0-9a-f]{{{len(commit)}}}", oid)):
            raise ValueError("Invalid remote preview tag response")
        refs[name] = oid
    if ref not in refs:
        raise ValueError("Invalid remote preview tag response")
    if refs.get(peeled_ref, refs[ref]) != commit:
        raise ValueError("Remote preview tag points to a different commit")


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
    starters = []
    for asset in assets:
        if not isinstance(asset, dict):
            raise ValueError("Invalid release asset object")
        name = asset.get("name")
        if not isinstance(name, str) or name in seen or name not in expected:
            raise ValueError("Unexpected or duplicate preexisting release asset")
        seen.add(name)
        if (asset.get("state") == "starter" and type(asset.get("size")) is int
                and asset["size"] == 0 and asset.get("digest") is None):
            starters.append(name)
            continue
        size, digest = expected[name]
        if (asset.get("state") != "uploaded" or type(asset.get("size")) is not int or
                asset["size"] != size or asset.get("digest") != f"sha256:{digest}"):
            raise ValueError("Existing asset digest, state or size mismatch: " + name)
    if starters:
        raise ValueError("GitHub left empty starter asset(s) in this draft: "
                         + ", ".join(sorted(starters))
                         + ". Remove only those empty entries from the draft, then select "
                           "'Re-run failed jobs' on the original workflow run.")
    return ["EXISTING", *(name for name in expected if name not in seen)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=pathlib.Path, required=True)
    parser.add_argument("--commit", required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--releases", type=pathlib.Path)
    mode.add_argument("--write-checksums", action="store_true")
    parser.add_argument("--git-remote", help="Git remote used to resolve the preview tag")
    parser.add_argument("--require-complete", action="store_true")
    args = parser.parse_args()
    if args.releases and not args.git_remote:
        parser.error("--releases requires --git-remote")
    if args.write_checksums and (args.git_remote or args.require_complete):
        parser.error("--git-remote and --require-complete require --releases")
    try:
        if args.write_checksums:
            write_checksums(args.directory, args.commit)
            expected_assets(args.directory, args.commit)
            return
        assets = expected_assets(args.directory, args.commit)
        verify_remote_tag(args.git_remote, args.commit)
        state = verify_releases(json.loads(args.releases.read_text(encoding="utf-8")), args.commit, assets)
        if args.require_complete and state != ["EXISTING"]:
            raise ValueError("Release missing expected verified assets")
    except (ValueError, OSError) as exc:
        parser.exit(2, f"verification failed: {exc}\n")
    print("\n".join(state))


if __name__ == "__main__":
    main()
