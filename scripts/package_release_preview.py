"""Package a verified hosted Windows developer preview without running an installer."""
import argparse
import hashlib
import json
import os
import pathlib
import re
import stat
import struct
import tempfile
import zipfile

ROOT_FILES = (
    "weasel.dll", "weaselx64.dll", "WeaselServer.exe", "WeaselDeployer.exe",
    "hagemi_worker.exe", "rime.dll", "WinSparkle.dll",
    "LICENSE.txt", "README.txt",
)
WIN32_FILES = (
    "Win32/rime.dll", "Win32/WinSparkle.dll", "Win32/WeaselServer.exe",
    "Win32/WeaselDeployer.exe",
)
PE_MACHINES = {
    "weasel.dll": {0x014C},
    "weaselx64.dll": {0x8664},
    "WeaselServer.exe": {0x8664},
    "WeaselDeployer.exe": {0x8664},
    "hagemi_worker.exe": {0x8664},
    "rime.dll": {0x8664},
    "WinSparkle.dll": {0x8664},
    **{name: {0x014C} for name in WIN32_FILES},
}
REPO_FILES = ("LICENSE", "README.md", "THIRD_PARTY_LICENSES.md", "upstream.lock.json")
PREVIEW_NOTE = """Hagemi_IME Windows developer preview (experimental, not a production installer).

This bundle was built on a GitHub-hosted Windows runner from the commit in
BUILD_INFO.json. It includes x86/x64 TSF libraries and an x64 default offline
Worker. No real AI endpoint, microphone or user credential is enabled by this
build. The pipeline has NOT registered or installed this IME on your computer.

Use only in an isolated Windows test environment. This ZIP deliberately
excludes upstream install/uninstall scripts, registration smoke executables,
and auxiliary download/update tools. It is not a validated installer and
does not supply system registration for the input method. Existing Rime or
Weasel installations must not be modified by these preview binaries.

See Source/THIRD_PARTY_LICENSES.md, Source/upstream.lock.json and the separate
immutable source archive. Further dependency/source and licensing review is
required before a public production distribution.
"""

def is_link(path):
    # Junctions/reparse points can escape the designated tree on Windows.
    st = path.lstat()
    return stat.S_ISLNK(st.st_mode) or bool(
        getattr(st, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    )

def checked_file(root, relative):
    p = root / relative
    if not p.is_file() or is_link(p) or p.stat().st_size == 0:
        raise ValueError(f"Missing, empty or linked input: {relative}")
    if not p.resolve().is_relative_to(root):
        raise ValueError(f"Input escapes source tree: {relative}")
    for parent in p.parents:
        if parent == root:
            break
        if is_link(parent):
            raise ValueError(f"Linked parent directory: {relative}")
    return p

def pe_machine_bytes(raw, name):
    if raw[:2] != b"MZ":
        raise ValueError(f"Not a PE executable: {name}")
    if len(raw) < 0x40:
        raise ValueError(f"Truncated PE header: {name}")
    off = struct.unpack_from("<I", raw, 0x3C)[0]
    if off < 0x40 or off > min(len(raw) - 6, 1024 * 1024):
        raise ValueError(f"Invalid PE offset: {name}")
    if raw[off:off + 4] != b"PE\0\0":
        raise ValueError(f"Invalid PE signature: {name}")
    return struct.unpack_from("<H", raw, off + 4)[0]


def deterministic_entry(archive, name, data):
    info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
    info.create_system = 3  # stable Unix file metadata across runner OSes
    info.external_attr = (stat.S_IFREG | 0o644) << 16
    archive.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)


def data_files(root):
    data = root / "data"
    if not data.is_dir() or is_link(data):
        raise ValueError("Missing or linked data directory")
    checked_file(root, "data/default.yaml")
    checked_file(root, "data/weasel.yaml")
    for path, dirs, files in os.walk(data, followlinks=False):
        base = pathlib.Path(path)
        for name in dirs:
            if is_link(base / name):
                raise ValueError(f"Linked data directory: {name}")
        for name in sorted(files):
            p = base / name
            rel = p.relative_to(root).as_posix()
            yield rel, checked_file(root, rel)

def reject_duplicate_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("Duplicate static data report key")
        result[key] = value
    return result


def read_static_data_report(path):
    # This separate report is generated in the same exclusive hosted build.
    # Bind the actual archive bytes to its exact path/size/digest entries.
    with pathlib.Path(path).open("rb") as stream:
        raw = stream.read(1024 * 1024 + 1)
    if not raw or len(raw) > 1024 * 1024:
        raise ValueError("Static data report size invalid")
    report = json.loads(raw, object_pairs_hook=reject_duplicate_keys)
    if (not isinstance(report, dict) or
        set(report) != {"static_data_only", "license_payload_verified", "assets"} or
        report["static_data_only"] is not True or report["license_payload_verified"] is not False or
        not isinstance(report["assets"], list) or len(report["assets"]) != 68):
        raise ValueError("Static data report contract invalid")
    entries = {}
    for item in report["assets"]:
        if not isinstance(item, dict) or set(item) != {"source", "target", "size", "sha256"}:
            raise ValueError("Static data report member invalid")
        name, target, size, digest = (item[k] for k in ("source", "target", "size", "sha256"))
        if (not isinstance(name, str) or not re.fullmatch(
                r"data/(?:[A-Za-z0-9_.-]+\.(?:yaml|txt|gram)|opencc/[A-Za-z0-9_.-]+\.(?:json|ocd2))", name)
                or target != "x64/" + name or type(size) is not int or size <= 0 or
                not isinstance(digest, str) or not re.fullmatch(r"[a-f0-9]{64}", digest) or
                name in entries):
            raise ValueError("Static data report member invalid")
        entries[name] = (size, digest)
    if len({name.casefold() for name in entries}) != len(entries):
        raise ValueError("Static data report path collision")
    return entries, hashlib.sha256(raw).hexdigest()


def package(repo, native, destination, sha, static_data_report=None):
    if not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", sha):
        raise ValueError("Expected exact hexadecimal commit SHA (40 or 64 characters)")
    repo, native, destination = (pathlib.Path(x).resolve(strict=True) for x in (repo, native, destination))
    files = []
    for rel in ROOT_FILES + WIN32_FILES:
        files.append((rel, checked_file(native, rel)))
    data_members = list(data_files(native))
    report_entries = report_digest = None
    if static_data_report is not None:
        report_entries, report_digest = read_static_data_report(static_data_report)
        if {rel for rel, _ in data_members} != set(report_entries):
            raise ValueError("Static data report does not match actual input paths")
    files.extend(data_members)
    for rel in REPO_FILES:
        files.append(("Source/" + rel, checked_file(repo, rel)))
    names = [rel.casefold() for rel, _ in files]
    if len(names) != len(set(names)):
        raise ValueError("Case-insensitive archive name collision")
    name = f"HagemiIME-preview-{sha[:12]}-windows-x86-x64.zip"
    out = destination / name
    if out.exists() or out.is_symlink():
        raise ValueError("Refusing to overwrite a release artifact")
    # The checked file bytes used for PE validation and digest are exactly the
    # bytes passed into the archive, not a separately re-opened copy.
    manifest = {}
    machines = {}
    fd, staging_name = tempfile.mkstemp(prefix=".preview-", suffix=".tmp", dir=destination)
    os.close(fd)
    staged = pathlib.Path(staging_name)
    try:
        with zipfile.ZipFile(staged, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
            for rel, path in sorted(files):
                data = path.read_bytes()
                if not data:
                    raise ValueError(f"Empty input: {rel}")
                if rel in PE_MACHINES:
                    arch = pe_machine_bytes(data, rel)
                    if arch not in PE_MACHINES[rel]:
                        raise ValueError(f"Unexpected PE machine for {rel}: {arch:04x}")
                    machines[rel] = f"0x{arch:04X}"
                digest = hashlib.sha256(data).hexdigest()
                if report_entries is not None and rel.startswith("data/"):
                    if report_entries[rel] != (len(data), digest):
                        raise ValueError("Static data report byte mismatch: " + rel)
                manifest[rel] = digest
                deterministic_entry(archive, rel, data)
            info = {
                "commit": sha, "build": "Windows developer preview",
                "installation_performed": False, "cloud_provider_enabled": False,
                "pe_machine": machines, "file_sha256": manifest,
            }
            if report_digest is not None:
                info["static_data_report_sha256"] = report_digest
            deterministic_entry(archive, "PREVIEW_README.txt", PREVIEW_NOTE.encode("utf-8"))
            deterministic_entry(archive, "BUILD_INFO.json",
                (json.dumps(info, indent=2, sort_keys=True) + "\n").encode("utf-8"))
        with zipfile.ZipFile(staged) as archive:
            if archive.testzip() is not None:
                raise ValueError("Release ZIP CRC verification failed")
            if archive.namelist().count("BUILD_INFO.json") != 1:
                raise ValueError("Release ZIP manifest missing")
            for rel, digest in manifest.items():
                with archive.open(rel) as member:
                    actual = hashlib.file_digest(member, "sha256").hexdigest()
                if actual != digest:
                    raise ValueError("Release ZIP member digest mismatch")
        # Atomic, no-replace publish of a successfully verified ZIP. Staging
        # and final path share the same filesystem. On failure leave no partial ZIP.
        try:
            os.link(staged, out)
        except FileExistsError as exc:
            raise ValueError("Refusing to overwrite a release artifact") from exc
    finally:
        staged.unlink(missing_ok=True)
    print(out)
    return out

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=pathlib.Path, required=True)
    parser.add_argument("--native-output", type=pathlib.Path, required=True)
    parser.add_argument("--destination", type=pathlib.Path, required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--static-data-report", type=pathlib.Path, required=True,
                        help="Exact report from the pinned static data verifier")
    args = parser.parse_args()
    package(args.repo, args.native_output, args.destination, args.commit, args.static_data_report)
