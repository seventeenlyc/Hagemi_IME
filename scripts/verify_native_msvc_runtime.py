"""Read-only audit of direct/delay MSVC redistributable imports in built PE helpers."""
import argparse
import hashlib
import json
import os
import stat
from pathlib import Path
import re

from installer_package_slice import MAX_PE_BYTES, parse_pe_bytes
from verify_installer_data import handle_version, identity, plain_directory, plain_file_stat

PRODUCTION = ("hagemi_worker.exe", "HagemiRegistrationTool.exe")
FIXTURE = ("hagemi_provider_fixture_worker.exe", "HagemiRegistrationFixture.exe")
# UCRT is a Windows component on the supported Windows 11 target. This
# check targets separate MSVC redistributable DLLs/debug UCRT, not a complete
# OS loader graph, actual runtime behavior, or a licensing attestation.
REDISTRIBUTABLE = re.compile(r"(?:msvcp|msvcr|vcruntime|concrt|vcomp)\d+(?:_[a-z0-9_]+)?d?\.dll")


def dynamic_msvc_import(name):
    name = name.lower()
    return name == "ucrtbased.dll" or REDISTRIBUTABLE.fullmatch(name) is not None


def audit_components(directory, fixture=False):
    root = plain_directory(Path(directory))
    records = []
    for name in PRODUCTION + (FIXTURE if fixture else ()):
        path = root / name
        info = plain_file_stat(path)
        if not 0 < info.st_size <= MAX_PE_BYTES:
            raise ValueError("native component size invalid: " + name)
        flags = os.O_RDONLY | getattr(os, "O_BINARY", 0) | getattr(os, "O_NOFOLLOW", 0)
        with os.fdopen(os.open(path, flags), "rb") as stream:
            opened = os.fstat(stream.fileno())
            if not stat.S_ISREG(opened.st_mode) or identity(opened) != identity(info):
                raise ValueError("native component identity changed: " + name)
            raw = stream.read(info.st_size + 1)
            if handle_version(os.fstat(stream.fileno())) != handle_version(opened):
                raise ValueError("native component identity changed: " + name)
        plain_directory(path.parent)
        if len(raw) != info.st_size or identity(plain_file_stat(path)) != identity(info):
            raise ValueError("native component identity changed: " + name)
        pe = parse_pe_bytes(raw)
        if pe["arch"] != "x64":
            raise ValueError("native component must be x64: " + name)
        forbidden = sorted({n for n in pe["imports"] + pe["delay_imports"] if dynamic_msvc_import(n)})
        if forbidden:
            raise ValueError(f"dynamic MSVC runtime import in {name}: {', '.join(forbidden)}")
        records.append({"name": name, "sha256": hashlib.sha256(raw).hexdigest(),
                        "arch": pe["arch"], "imports": pe["imports"], "delay_imports": pe["delay_imports"]})
    return {"direct_and_delay_msvc_runtime_imports_absent": True,
            "loader_closure_verified": False, "components": records}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--components-dir", type=Path, required=True)
    parser.add_argument("--fixture", action="store_true")
    args = parser.parse_args()
    print(json.dumps(audit_components(args.components_dir, args.fixture), indent=2, sort_keys=True))
