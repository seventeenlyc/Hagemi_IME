"""Check the exact OpenCC PoC's vendored RapidJSON/TCLAP headers and upstream notices.

This checks input evidence only. It never extracts archives or claims final
installer license or corresponding-source closure.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import tarfile

from verify_librime_rebuild_inputs import load_lock

ROOT = Path(__file__).resolve().parents[1]
ARCHIVES = {
    "opencc.tar.gz": (11845458, "8b27931630abab1136b7c3ee920e4a95e78cb84a3cab4670198172bc82104844",
                      "OpenCC-025f371dc76b598d77384fbdab90c937471844d8"),
    "rapidjson.tar.gz": (1116703, "2d2601a82d2d3b7e143a3c8d43ef616671391034bc46891a9816b79cf2d3e7a8",
                        "rapidjson-24b5e7a8b27f42fa16b96fc70aade9106cf7102f"),
    "tclap.tar.gz": (130256, "8e02340d1ca762f9b7c49c62c8f07a37fc9f9f87d58051987ce7e73a95921871",
                    "tclap-58c5c8ef24111072fc21fb723f8ab45d23395809"),
}
OPENCC_COMMIT = "025f371dc76b598d77384fbdab90c937471844d8"
# These two Autotools files are not included by the CMake build. Only
# these exact names may be excluded; all other ordinary files must match.
EXCLUSIONS = {"TCLAP": (("Makefile.am", "Makefile.in"), ("Makefile.am",))}
VENDORS = (
    ("RapidJSON", "rapidjson.tar.gz", "deps/rapidjson-1.1.0/rapidjson/",
     "include/rapidjson/", 38, "license.txt", "RAPIDJSON_BCR_LICENSE.txt",
     5152, "a140e5d46fe734a1c78f1a3c3ef207871dd75648be71fdda8e309b23ab8b1f32"),
    ("TCLAP", "tclap.tar.gz", "deps/tclap-1.2.5/tclap/",
     "include/tclap/", 25, "COPYING", "TCLAP_1_2_5_COPYING.txt",
     1142, "cd81a61d47aeb1ed63036ca260baee37719923bbd7ebd988ec4edae128f3b6eb"),
)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def checked_bytes(path, count, digest):
    # Hash and parse the same bounded immutable buffer; no path reopen.
    with path.open("rb") as stream:
        raw = stream.read(count + 1)
    if len(raw) != count or sha(raw) != digest:
        raise ValueError("pinned input mismatch: " + path.name)
    return raw


def verify_poc_lock(lock):
    entries = [item for item in lock["archives"] if item["name"] == "opencc.tar.gz"]
    size, digest, root = ARCHIVES["opencc.tar.gz"]
    expected = {"name": "opencc.tar.gz", "repo": "BYVoid/OpenCC",
                "commit": OPENCC_COMMIT, "size": size, "sha256": digest,
                "root": root, "format": "tar.gz", "role": "poc_runtime",
                "url": "https://codeload.github.com/BYVoid/OpenCC/tar.gz/" + OPENCC_COMMIT}
    if len(entries) != 1 or any(entries[0].get(k) != v for k, v in expected.items()):
        raise ValueError("OpenCC vendor evidence does not match the PoC input lock")


def members(raw, root, prefixes, notices=()):
    """Read selected regular members only, with no filesystem extraction."""
    result = {}
    seen = set()
    total = 0
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:gz") as archive:
        for member in archive:
            parts = member.name.split("/")
            if (parts[0] != root or any(not p or p in (".", "..") or
                    "\\" in p or ":" in p or "\x00" in p for p in parts)):
                raise ValueError("invalid archive member")
            if member.name.casefold() in seen:
                raise ValueError("duplicate archive member")
            seen.add(member.name.casefold())
            if len(seen) > 5000:
                raise ValueError("archive member count exceeded")
            if member.size < 0 or member.size > 64 * 1024 * 1024:
                raise ValueError("archive member size exceeded")
            total += member.size
            if total > 128 * 1024 * 1024:
                raise ValueError("archive total size exceeded")
            relative = "/".join(parts[1:])
            wanted = relative in notices or any(
                relative.startswith(prefix) for prefix in prefixes)
            if member.isdir() and relative not in notices:
                continue
            if not wanted:
                continue
            if not member.isfile() or member.size > 1024 * 1024:
                raise ValueError("unexpected selected archive member")
            with archive.extractfile(member) as stream:
                data = stream.read(member.size + 1)
            if len(data) != member.size:
                raise ValueError("truncated archive member")
            result[relative] = data
    return result


def compare_headers(vendor, upstream, vp, up, expected, exclusions=((), ())):
    a = {p[len(vp):]: data for p, data in vendor.items() if p.startswith(vp)}
    b = {p[len(up):]: data for p, data in upstream.items() if p.startswith(up)}
    excluded = {}
    for label, entries, permitted in (("vendor", a, exclusions[0]),
                                       ("upstream", b, exclusions[1])):
        if not set(permitted) <= set(entries):
            raise ValueError("expected excluded build metadata missing")
        excluded[label] = [{"path": p, "size": len(entries[p]), "sha256": sha(entries[p])}
                           for p in sorted(permitted)]
        for p in permitted:
            del entries[p]
    if len(a) != expected or set(a) != set(b) or a != b:
        raise ValueError("vendored source inventory or bytes differ")
    return ([{"path": p, "size": len(a[p]), "sha256": sha(a[p])} for p in sorted(a)],
            excluded)


def verify(directory, license_dir):
    verify_poc_lock(load_lock())
    raw = {name: checked_bytes(directory / name, size, digest)
           for name, (size, digest, _) in ARCHIVES.items()}
    cc = members(raw["opencc.tar.gz"], ARCHIVES["opencc.tar.gz"][2],
                 tuple(v[2] for v in VENDORS))
    reports = []
    for name, archive, vp, up, count, notice, filename, size, digest in VENDORS:
        upstream = members(raw[archive], ARCHIVES[archive][2], (up,), (notice,))
        actual = upstream.get(notice)
        retained = checked_bytes(license_dir / filename, size, digest)
        if actual is None or actual != retained:
            raise ValueError("upstream notice mismatch: " + name)
        headers, excluded = compare_headers(cc, upstream, vp, up, count,
                                             EXCLUSIONS.get(name, ((), ())))
        reports.append({"name": name, "archive": archive, "matching_headers": headers,
                        "excluded_build_metadata": excluded,
                        "notice_sha256": digest, "notice_size": size})
    return {"schema_version": 1, "scope": "opencc_poc_input_evidence",
            "production_release_ready": False, "complete_corresponding_source_verified": False,
            "archives": {name: spec[1] for name, spec in ARCHIVES.items()},
            "vendors": reports}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive-dir", type=Path, required=True)
    parser.add_argument("--report", type=Path, required=True)
    args = parser.parse_args()
    report = verify(args.archive_dir, ROOT / "installer/licenses")
    # Exclusive output prevents accidentally overwriting a previous result.
    with args.report.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(report, stream, sort_keys=True, indent=2)
        stream.write("\n")
    print("Verified complete vendored header inventories and exact notices: RapidJSON 38/38; TCLAP 25/25.")
    print("PoC source input evidence only; production release remains unverified.")


if __name__ == "__main__":
    main()
