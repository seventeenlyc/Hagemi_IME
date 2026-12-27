"""Verify fixed librime preview metadata and partial source-license evidence.

Read-only. Archive bytes were independently checked before extracting members.
This is not a source rebuild, complete legal review, or production packaging gate.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat

ROOT = Path(__file__).resolve().parents[1]
LOCK_BYTES_SHA256 = "3183f6227692652e8e5a01c7097c97a04d6bb71c11de23abc0e264b657e09477"
LOCK_PATH = "installer/deps_source.lock.json"


def duplicate_keys(items):
    result = {}
    for key, value in items:
        if key in result:
            raise ValueError("duplicate source evidence key")
        result[key] = value
    return result


def ordinary(path, directory=False):
    info = path.lstat()
    if (getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
            or (directory and not stat.S_ISDIR(info.st_mode))
            or (not directory and (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1))):
        raise ValueError("linked or unexpected source evidence path: " + path.name)
    return info


def identity(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_nlink


def read_exact(root, relative, size, sha256=None):
    if not isinstance(relative, str) or not re.fullmatch(r"[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*", relative) or any(
            p in (".", "..") or p.endswith(".") for p in relative.split("/")):
        raise ValueError("unsafe evidence relative path")
    root = Path(root).absolute()
    if ".." in root.parts or root.drive.startswith("\\\\"):
        raise ValueError("unsafe evidence root")
    path = root / relative
    for p in reversed(path.parents):
        ordinary(p, directory=True)
    before = ordinary(path)
    if type(size) is not int or not 0 < size <= 256 * 1024 or before.st_size != size:
        raise ValueError("source evidence size mismatch: " + relative)
    flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        opened = os.fstat(stream.fileno())
        if identity(opened) != identity(before) or not stat.S_ISREG(opened.st_mode):
            raise ValueError("source evidence identity mismatch: " + relative)
        raw = stream.read(size + 1)
        after = os.fstat(stream.fileno())
        if (identity(after), after.st_mtime_ns, after.st_ctime_ns) != (
                identity(opened), opened.st_mtime_ns, opened.st_ctime_ns):
            raise ValueError("source evidence changed during read: " + relative)
    for p in reversed(path.parents):
        ordinary(p, directory=True)
    if identity(ordinary(path)) != identity(before) or len(raw) != size:
        raise ValueError("source evidence changed: " + relative)
    if sha256 is not None and hashlib.sha256(raw).hexdigest() != sha256:
        raise ValueError("source evidence digest mismatch: " + relative)
    return raw


def load_reviewed_lock(root=ROOT):
    root = Path(root)
    size = ordinary(root / LOCK_PATH).st_size
    raw = read_exact(root, LOCK_PATH, size, LOCK_BYTES_SHA256)
    lock = json.loads(raw.decode("utf-8"), object_pairs_hook=duplicate_keys)
    if (lock["schema_version"] != 1 or lock["production_release_ready"] is not False or
        lock["complete_corresponding_source_verified"] is not False or lock["source_rebuild_required"] is not True):
        raise ValueError("preview evidence must not claim source closure")
    return lock


def verify_archive_pins(archives, reviewed_lock):
    """Bind the actual native archive records to the independently reviewed lock."""
    for name, sha in reviewed_lock["archives"].items():
        pin = archives.get(name)
        if (not isinstance(pin, dict) or pin.get("name") != name or
                pin.get("algorithm") != "sha256" or pin.get("digest") != sha):
            raise ValueError("preview binary archive pin changed: " + name)


def verify_repo(root=ROOT):
    root = Path(root)
    lock = load_reviewed_lock(root)
    path = "native-dependencies.lock.json"
    native = json.loads(read_exact(root, path, ordinary(root / path).st_size).decode("utf-8"),
                        object_pairs_hook=duplicate_keys)
    archives = {entry["name"]: entry for entry in native["archives"]}
    if len(archives) != len(native["archives"]):
        raise ValueError("duplicate native archive pin")
    verify_archive_pins(archives, lock)
    for e in lock["archive_members"]:
        raw = read_exact(root, e["repo_evidence"], e["size"], e["sha256"])
        if e["observed_version"] is not None:
            if ('set(PACKAGE_VERSION "' + e["observed_version"] + '")') not in raw.decode("utf-8").splitlines():
                raise ValueError("version evidence field mismatch: " + e["member"])
        if e["member"] == "version-info.txt":
            lines = raw.decode("utf-8").splitlines()
            expected = ["RIME_PLUGINS=" + " ".join(p["repo"] for p in lock["observed_plugins"]) + " ",
                        "librime ", lock["librime"]["version"]]
            for p in lock["observed_plugins"]:
                if not re.fullmatch("[0-9a-f]{40}", p["commit"]) or not p["commit"].startswith(p["short"]):
                    raise ValueError("plugin source pin does not match observed version")
                expected.extend((p["repo"] + " ", p["short"]))
            if lines != expected:
                raise ValueError("unexpected actual librime version evidence")
    for e in lock["license_source_references"]:
        raw = read_exact(root, e["license_path"], e["license_size"], e["license_sha256"])
        blob = hashlib.sha1(f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest()
        if blob != e["license_git_blob_sha1"] or not raw.decode("utf-8").strip() or b"\0" in raw:
            raise ValueError("source license text mismatch: " + e["name"])
    return {"scope": lock["scope"], "production_release_ready": False,
            "complete_corresponding_source_verified": False,
            "archive_members": len(lock["archive_members"]),
            "license_source_references": len(lock["license_source_references"]),
            "unproven": lock["unproven"]}


def verify_extracted(extracts, repo=ROOT):
    """Read each member from its own verified archive extraction, never an overlay."""
    lock = load_reviewed_lock(repo)
    observed = []
    expected = {(arch, kind) for arch in ("x86", "x64") for kind in ("core", "deps")}
    if set(extracts) != expected or len({Path(p).resolve(strict=True) for p in extracts.values()}) != 4:
        raise ValueError("expected four separate librime archive extractions")
    for e in lock["archive_members"]:
        raw = read_exact(extracts[(e["architecture"], e["archive_kind"])], e["member"], e["size"], e["sha256"])
        observed.append({"architecture": e["architecture"], "archive_kind": e["archive_kind"], "member": e["member"],
                         "sha256": hashlib.sha256(raw).hexdigest()})
    return observed


if __name__ == "__main__":
    print(json.dumps(verify_repo(), indent=2, sort_keys=True))
