#!/usr/bin/env python3
"""Cross-platform unittest suite for scripts/installer_package_slice.py."""

from __future__ import annotations

import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = ROOT_DIR / "scripts"
sys.path.insert(0, str(SCRIPTS_DIR))

import installer_package_slice as ips  # noqa: E402


def build_synthetic_pe(
    arch: str,
    imports: list[str] | None = None,
    delay_imports: list[str] | None = None,
) -> bytes:
    """Build a minimal valid PE32 (x86) or PE32+ (x64) binary with real import tables."""
    imports = imports or []
    delay_imports = delay_imports or []

    is_x64 = arch == "x64"
    machine = 0x8664 if is_x64 else 0x014C
    magic = 0x020B if is_x64 else 0x010B
    opt_size = 240 if is_x64 else 224
    num_dirs = 16

    e_lfanew = 0x40
    header_size = e_lfanew + 4 + 20 + opt_size + 40  # 1 section header
    raw_ptr = 0x200
    vaddr = 0x1000

    # Build .rdata section containing import descriptors, delay descriptors, and ASCII names.
    rdata = bytearray()

    def add_cstr(name: str) -> int:
        rva = vaddr + len(rdata)
        rdata.extend(name.encode("ascii") + b"\x00")
        return rva

    imp_rva = 0
    imp_size = 0
    if imports:
        imp_names = [add_cstr(n) for n in imports]
        while len(rdata) % 4 != 0:
            rdata.append(0)
        imp_rva = vaddr + len(rdata)
        for name_rva in imp_names:
            rdata.extend(struct.pack("<IIIII", 0, 0, 0, name_rva, 0))
        rdata.extend(b"\x00" * 20)
        imp_size = len(imports) * 20 + 20

    dly_rva = 0
    dly_size = 0
    if delay_imports:
        dly_names = [add_cstr(n) for n in delay_imports]
        while len(rdata) % 4 != 0:
            rdata.append(0)
        dly_rva = vaddr + len(rdata)
        for name_rva in dly_names:
            rdata.extend(struct.pack("<IIIIIIII", 1, name_rva, 0, 0, 0, 0, 0, 0))
        rdata.extend(b"\x00" * 32)
        dly_size = len(delay_imports) * 32 + 32

    if not rdata:
        rdata.extend(b"\x00" * 16)

    buf = bytearray(raw_ptr + len(rdata))
    # DOS header
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, e_lfanew)
    # PE signature + COFF header
    buf[e_lfanew : e_lfanew + 4] = b"PE\x00\x00"
    coff_off = e_lfanew + 4
    struct.pack_into("<HHIIIHH", buf, coff_off, machine, 1, 0, 0, 0, opt_size, 0x2000)

    # Optional header
    opt_off = coff_off + 20
    struct.pack_into("<H", buf, opt_off, magic)
    if is_x64:
        struct.pack_into("<I", buf, opt_off + 108, num_dirs)
        dd_off = opt_off + 112
    else:
        struct.pack_into("<I", buf, opt_off + 92, num_dirs)
        dd_off = opt_off + 96

    # Data directories
    if imp_rva:
        struct.pack_into("<II", buf, dd_off + 1 * 8, imp_rva, imp_size)
    if dly_rva:
        struct.pack_into("<II", buf, dd_off + 13 * 8, dly_rva, dly_size)

    # Single section header (.rdata)
    sec_off = opt_off + opt_size
    assert sec_off + 40 <= raw_ptr and header_size <= raw_ptr
    buf[sec_off : sec_off + 6] = b".rdata"
    struct.pack_into("<IIII", buf, sec_off + 8, len(rdata), vaddr, len(rdata), raw_ptr)

    # Copy section payload
    buf[raw_ptr : raw_ptr + len(rdata)] = rdata
    return bytes(buf)


class InstallerPackageSliceTests(unittest.TestCase):
    def test_valid_pe32_pe64_staging_and_deterministic_nsis(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "src"
            root.mkdir()
            (root / "THIRD_PARTY_LICENSE.txt").write_text("MIT License\n", encoding="utf-8")
            (root / "x64").mkdir()
            (root / "x86").mkdir()

            (root / "x64" / "core64.dll").write_bytes(
                build_synthetic_pe("x64", imports=["kernel32.dll"], delay_imports=["winhttp.dll"])
            )
            (root / "x64" / "ime64.dll").write_bytes(
                build_synthetic_pe("x64", imports=["core64.dll", "user32.dll"])
            )
            (root / "x86" / "core32.dll").write_bytes(
                build_synthetic_pe("x86", imports=["kernel32.dll"])
            )

            spec = {
                "assets": [
                    {
                        "source_path": "x64/core64.dll",
                        "target_path": "bin/x64/core64.dll",
                        "arch": "x64",
                        "is_third_party": True,
                        "license_id": "MIT",
                        "license_file": "THIRD_PARTY_LICENSE.txt",
                    },
                    {
                        "source_path": "x64/ime64.dll",
                        "target_path": "bin/x64/ime64.dll",
                        "arch": "x64",
                    },
                    {
                        "source_path": "x86/core32.dll",
                        "target_path": "bin/x86/core32.dll",
                        "arch": "x86",
                    },
                    {"source_path": "THIRD_PARTY_LICENSE.txt", "target_path": "licenses/THIRD_PARTY_LICENSE.txt", "arch": "data"},
                ]
            }

            m1 = ips.build_and_verify_manifest(spec, root)
            self.assertEqual(m1["status"], "pass")
            self.assertEqual(m1["asset_count"], 4)

            m2 = ips.build_and_verify_manifest({"assets": list(reversed(spec["assets"]))}, root)
            self.assertEqual(
                json.dumps(m1, sort_keys=True),
                json.dumps(m2, sort_keys=True),
            )

            stage_dir = Path(tmp) / "stage"
            nsi_path = ips.stage_package(m1, root, stage_dir)
            nsi_text = nsi_path.read_text(encoding="utf-8")

            # Verify zero registry/TSF/autostart/exec operations in experimental script.
            for forbidden in ("WriteReg", "RegDLL", "regsvr32", "ExecWait", "RunOnce"):
                self.assertNotIn(forbidden, nsi_text)
            self.assertEqual(nsi_text, ips.render_experimental_nsis(m2))

    def test_import_metadata_must_be_inside_declared_virtual_and_raw_ranges(self) -> None:
        for arch in ("x86", "x64"):
            for directory in (1, 13):
                with self.subTest(arch=arch, directory=directory):
                    original = build_synthetic_pe(arch,
                        imports=["kernel32.dll"] if directory == 1 else [],
                        delay_imports=["kernel32.dll"] if directory == 13 else [])
                    section = 0x40 + 24 + (240 if arch == "x64" else 224)
                    dd = 0x40 + 24 + (112 if arch == "x64" else 96)
                    raw_size = struct.unpack_from("<I", original, section + 16)[0]
                    # Alignment padding is permitted when metadata remains inside VirtualSize.
                    padded = bytearray(original + b"\0" * 64)
                    struct.pack_into("<I", padded, section + 16, raw_size + 64)
                    ips.parse_pe_bytes(bytes(padded))
                    # Both directory kinds must reject a descriptor in raw-only padding.
                    for virtual_size in (0, 1):
                        changed = bytearray(padded)
                        struct.pack_into("<I", changed, section + 8, virtual_size)
                        with self.assertRaises(ips.PeParseError):
                            ips.parse_pe_bytes(bytes(changed))
                    # The full directory can fit, but the DLL name must not terminate
                    # beyond VirtualSize. The old raw-only reader accepted this case.
                    d_rva, _ = struct.unpack_from("<II", padded, dd + directory * 8)
                    name_field = 12 if directory == 1 else 4
                    changed = bytearray(padded)
                    name = b"kernel32.dll\0"
                    changed[0x200 + raw_size:0x200 + raw_size + len(name)] = name
                    struct.pack_into("<I", changed, 0x200 + d_rva - 0x1000 + name_field, 0x1000 + raw_size)
                    struct.pack_into("<I", changed, section + 8, raw_size + len(name) - 1)
                    with self.assertRaisesRegex(ips.PeParseError, "unterminated DLL name"):
                        ips.parse_pe_bytes(bytes(changed))
                    # The same name is accepted when its terminating byte is within both ranges.
                    struct.pack_into("<I", changed, section + 8, raw_size + len(name))
                    ips.parse_pe_bytes(bytes(changed))
                    # A virtual range larger than its raw backing cannot supply metadata.
                    changed = bytearray(original)
                    struct.pack_into("<I", changed, section + 8, raw_size + 64)
                    struct.pack_into("<I", changed, section + 16, 1)
                    with self.assertRaises(ips.PeParseError):
                        ips.parse_pe_bytes(bytes(changed))

    def test_corrupt_pe_and_arch_mismatch_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "bad.dll").write_bytes(b"NOT_A_PE_FILE")
            (root / "real_x64.dll").write_bytes(build_synthetic_pe("x64", imports=["kernel32.dll"]))

            spec = {
                "assets": [
                    {"source_path": "bad.dll", "target_path": "bin/bad.dll", "arch": "x64"},
                    {"source_path": "real_x64.dll", "target_path": "bin/mismatch.dll", "arch": "x86"},
                ]
            }
            m = ips.build_and_verify_manifest(spec, root)
            self.assertEqual(m["status"], "fail")
            codes = {f["code"] for f in m["findings"]}
            self.assertIn("CORRUPT_PE", codes)
            self.assertIn("ARCH_MISMATCH", codes)

    def test_missing_dep_cross_arch_duplicate_and_path_conflicts(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a64.dll").write_bytes(build_synthetic_pe("x64", imports=["missing_lib.dll"]))
            (root / "b86.dll").write_bytes(build_synthetic_pe("x86", imports=["a64.dll"]))
            (root / "c.txt").write_text("data", encoding="utf-8")
            (root / "d.txt").write_text("data2", encoding="utf-8")

            spec = {
                "assets": [
                    {"source_path": "a64.dll", "target_path": "bin/a64.dll", "arch": "x64"},
                    {"source_path": "b86.dll", "target_path": "bin/b86.dll", "arch": "x86"},
                    {"source_path": "c.txt", "target_path": "bin/a64.dll/nested.txt", "arch": "data"},
                    {"source_path": "d.txt", "target_path": "BIN/B86.DLL", "arch": "data"},
                    {"source_path": "../escape.dll", "target_path": "bin/escape.dll", "arch": "x64"},
                ]
            }
            m = ips.build_and_verify_manifest(spec, root)
            self.assertEqual(m["status"], "fail")
            codes = {f["code"] for f in m["findings"]}
            self.assertIn("MISSING_DEPENDENCY", codes)
            self.assertIn("CROSS_ARCH_IMPORT", codes)
            self.assertIn("PATH_TYPE_CONFLICT", codes)
            self.assertIn("DUPLICATE_TARGET_PATH", codes)
            self.assertIn("INVALID_SOURCE_PATH", codes)

    def test_missing_third_party_license_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tp.dll").write_bytes(build_synthetic_pe("x64", imports=["kernel32.dll"]))
            spec = {
                "assets": [
                    {
                        "source_path": "tp.dll",
                        "target_path": "bin/tp.dll",
                        "arch": "x64",
                        "is_third_party": True,
                        "license_id": "",
                        "license_file": "missing_lic.txt",
                    }
                ]
            }
            m = ips.build_and_verify_manifest(spec, root)
            self.assertEqual(m["status"], "fail")
            self.assertTrue(any(f["code"] == "MISSING_LICENSE" for f in m["findings"]))

    def test_license_asset_must_be_independent_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tp.dll").write_bytes(build_synthetic_pe("x64"))
            (root / "other.dll").write_bytes(build_synthetic_pe("x64"))
            (root / "blank.txt").write_text("  \n", encoding="utf-8")
            (root / "binary.txt").write_bytes(b"\x00\xff")
            (root / "license.txt").write_text("MIT License\n", encoding="utf-8")
            for name in ("tp.dll", "other.dll", "blank.txt", "binary.txt", "license.txt"):
                with self.subTest(name=name):
                    assets = [{"source_path": "tp.dll", "target_path": "tp.dll", "arch": "x64",
                               "is_third_party": True, "license_id": "MIT", "license_file": name}]
                    if name != "tp.dll":
                        assets.append({"source_path": name, "target_path": name,
                                       "arch": "x64" if name.endswith(".dll") else "data"})
                    result = ips.build_and_verify_manifest({"assets": assets}, root)
                    self.assertEqual(result["status"], "pass" if name == "license.txt" else "fail")
                    if name != "license.txt":
                        self.assertTrue(any(f["code"] == "MISSING_LICENSE" for f in result["findings"]))

    def test_bad_directory_size_and_missing_terminator(self):
        for arch, opt in (("x86", 96), ("x64", 112)):
            for delay, index, width in ((False, 1, 20), (True, 13, 32)):
                baseline = build_synthetic_pe(arch, delay_imports=["missing.dll"] if delay else [], imports=[] if delay else ["missing.dll"])
                dd = 0x40 + 24 + opt + 8*index
                for size in (1, width, 0xFFFFFFFF):
                    data = bytearray(baseline)
                    struct.pack_into("<I", data, dd+4, size)
                    with self.subTest(arch=arch, delay=delay, size=size), self.assertRaises(ips.PeParseError):
                        ips.parse_pe_bytes(bytes(data))

    def test_stage_refuses_existing_directory_and_changed_bytes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); src = root/"src"; src.mkdir(); stage=root/"stage"; stage.mkdir()
            (stage/"sentinel").write_text("keep")
            exe=src/"x.dll"; exe.write_bytes(build_synthetic_pe("x64", ["kernel32.dll"]))
            m=ips.build_and_verify_manifest({"assets":[{"source_path":"x.dll","target_path":"x.dll","arch":"x64"}]},src)
            self.assertEqual(m["status"],"pass")
            with self.assertRaises(FileExistsError):
                ips.stage_package(m,src,stage)
            self.assertEqual((stage/"sentinel").read_text(),"keep")
            exe.write_bytes(b"changed")
            with self.assertRaisesRegex(ips.ManifestInputError,"changed"):
                ips.stage_package(m,src,root/"new-stage")
            self.assertFalse((root/"new-stage"/"hagemi_ime_experimental.nsi").exists())

    def test_license_escape_and_nsis_variable_and_invalid_schema(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp); src=root/"src"; src.mkdir()
            (src/"x.dll").write_bytes(build_synthetic_pe("x64"))
            rec={"source_path":"x.dll","target_path":"$TEMP/x.dll","arch":"x64"}
            self.assertEqual(ips.build_and_verify_manifest({"assets":[rec]},src)["status"],"fail")
            with self.assertRaises(ips.ManifestInputError):
                ips.build_and_verify_manifest({"assets":[{**rec,"is_third_party":"false"}]},src)
            with self.assertRaises(ips.ManifestInputError):
                ips._unique_pairs([("assets",[]),("assets",[])])
            (root/"external.txt").write_text("outside")
            try:
                (src/"license.txt").symlink_to(root/"external.txt")
            except OSError:
                return
            rec={**rec,"target_path":"x.dll","is_third_party":True,"license_id":"MIT","license_file":"license.txt"}
            m=ips.build_and_verify_manifest({"assets":[rec]},src)
            self.assertEqual(m["status"],"fail")
            self.assertIn("MISSING_LICENSE",{f["code"] for f in m["findings"]})


if __name__ == "__main__":
    unittest.main()