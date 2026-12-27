"""Check fixed librime source rebuild input archives without executing their code.

A successful check describes these *candidate* inputs only. It cannot establish
the corresponding source for the legacy binary preview or authorize publication.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "installer/librime_rebuild_inputs.lock.json"
LOCK_SHA256 = "6ce855522d370f3d1a15eec6ba7a5e3cf8ac05472eafef7e2bfb32fe9e44d323"
DEVICES = {"CON", "PRN", "AUX", "NUL"} | {f"{p}{n}" for p in ("COM", "LPT") for n in "123456789¹²³"}


def pairs(pairs):
    output = {}
    for k, v in pairs:
        if k in output:
            raise ValueError("duplicate manifest key")
        output[k] = v
    return output


def load_lock(path=LOCK):
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != LOCK_SHA256:
        raise ValueError("candidate input lock digest mismatch")
    result = json.loads(raw, object_pairs_hook=pairs)
    if (result["schema_version"] != 1 or result["production_release_ready"] is not False or
            result["complete_corresponding_source_verified"] is not False or
            result["enable_librime_lua"] is not False):
        raise ValueError("candidate must not claim production readiness")
    return result


def file_id(st):
    return (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns, st.st_nlink)


def ordinary(path, directory=False):
    info = path.lstat()
    if (getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
            or (directory and not stat.S_ISDIR(info.st_mode))
            or (not directory and (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1))):
        raise ValueError("linked or unexpected candidate input: " + path.name)
    return info


def verify_path(path):
    if len(path) > 1024:
        raise ValueError("overlong source archive member")
    parts = path.split("/")
    if any(not part or part in (".", "..") or part[-1] in " ." or
           part.split(".")[0].rstrip(" ").upper() in DEVICES or
           re.search(r'[<>:"\\|?*\x00-\x1f]', part) for part in parts):
        raise ValueError("unsafe source archive member path")
    return parts


def digest_member(data, ref):
    if len(data) != ref["size"] or hashlib.sha256(data).hexdigest() != ref["sha256"]:
        raise ValueError("candidate license member digest mismatch: " + ref["path"])
    git_blob = ref.get("git_blob_sha1")
    if git_blob is not None and hashlib.sha1(f"blob {len(data)}\0".encode("ascii") + data).hexdigest() != git_blob:
        raise ValueError("candidate license member Git blob mismatch")


def verify_tar(stream, entry):
    seen = {}
    spellings = {}
    total = 0
    licenses = {}
    expected = {entry["root"] + "/" + ref["path"]: ref for ref in entry["license_members"]}
    with tarfile.open(fileobj=stream, mode="r:gz") as archive:
        for member in archive:
            parts = verify_path(member.name)
            if parts[0] != entry["root"] or member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE, tarfile.DIRTYPE):
                raise ValueError("unexpected candidate archive member type or root")
            for index in range(1, len(parts) + 1):
                prefix = "/".join(parts[:index])
                prior = spellings.setdefault(prefix.casefold(), prefix)
                if prior != prefix:
                    raise ValueError("case-colliding source archive path prefix")
            key = member.name.casefold()
            if key in seen:
                raise ValueError("duplicate/case-colliding source archive member")
            seen[key] = member.isdir()
            if len(seen) > entry["member_count"]:
                raise ValueError("source archive member count exceeded")
            if member.isfile():
                if member.size < 0:
                    raise ValueError("negative source archive member size")
                total += member.size
                if total > entry["uncompressed_file_bytes"]:
                    raise ValueError("source archive bytes exceeded")
            if member.name in expected:
                ref = expected[member.name]
                if not member.isfile() or member.size != ref["size"] or member.size > 256*1024:
                    raise ValueError("unexpected license member")
                with archive.extractfile(member) as file:
                    digest_member(file.read(ref["size"] + 1), ref)
                licenses[ref["path"]] = ref["sha256"]
        for key in seen:
            parts = key.split("/")
            for i in range(1, len(parts)):
                parent = "/".join(parts[:i])
                if parent in seen and not seen[parent]:
                    raise ValueError("file occupies candidate archive directory")
    if seen.get(entry["root"].casefold()) is not True or (
            len(seen) != entry["member_count"] or total != entry["uncompressed_file_bytes"]):
        raise ValueError("candidate source archive shape mismatch")
    if set(licenses) != {ref["path"] for ref in entry["license_members"]}:
        raise ValueError("candidate archive license missing")
    return licenses


def verify_archive(path, entry, sevenzip="7z"):
    path = Path(path).absolute()
    for parent in reversed(path.parents):
        ordinary(parent, True)
    if path.name != entry["name"]:
        raise ValueError("candidate archive filename mismatch")
    before = ordinary(path)
    if before.st_size != entry["size"]:
        raise ValueError("candidate archive size mismatch")
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        if file_id(os.fstat(stream.fileno())) != file_id(before):
            raise ValueError("candidate archive identity mismatch")
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if digest != entry["sha256"]:
            raise ValueError("candidate archive digest mismatch")
        if entry["format"] == "tar.gz":
            stream.seek(0)
            licenses = verify_tar(stream, entry)
        elif entry["format"] == "7z" and entry["name"] == "boost_1_92_0.7z":
            # Only the exact reviewed official archive reaches the decoder.
            licenses = {}
            for ref in entry["license_members"]:
                name = entry["root"] + "/" + ref["path"]
                result = subprocess.run([sevenzip, "e", "-so", "-bd", str(path), name],
                                        check=True, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, timeout=120)
                digest_member(result.stdout, ref)
                licenses[ref["path"]] = ref["sha256"]
        else:
            raise ValueError("unsupported reviewed archive format")
        if file_id(os.fstat(stream.fileno())) != file_id(before):
            raise ValueError("candidate archive changed")
    for parent in reversed(path.parents):
        ordinary(parent, True)
    if file_id(ordinary(path)) != file_id(before):
        raise ValueError("candidate archive identity changed")
    return {"name": entry["name"], "commit": entry["commit"], "role": entry["role"],
            "sha256": digest, "size": entry["size"], "licenses": licenses}


def verify_inputs(directory, manifest, poc_only=False, sevenzip="7z"):
    directory = Path(directory).absolute()
    if ".." in directory.parts or directory.drive.startswith("\\\\"):
        raise ValueError("unsafe source input directory")
    ordinary(directory, True)
    selected = [entry for entry in manifest["archives"]
                if not poc_only or entry["role"] == "poc_runtime"]
    if len(selected) != (8 if poc_only else 10):
        raise ValueError("unexpected fixed archive set")
    reports = [verify_archive(directory / entry["name"], entry, sevenzip) for entry in selected]
    return {"scope": manifest["scope"], "poc_only": poc_only,
            "production_release_ready": False, "complete_corresponding_source_verified": False,
            "enable_librime_lua": False, "archives_verified": reports,
            "unresolved": manifest["unresolved"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive-dir", required=True, type=Path)
    parser.add_argument("--poc-only", action="store_true")
    parser.add_argument("--sevenzip", default="7z")
    args = parser.parse_args()
    print(json.dumps(verify_inputs(args.archive_dir, load_lock(), args.poc_only, args.sevenzip), indent=2))


if __name__ == "__main__":
    main()

