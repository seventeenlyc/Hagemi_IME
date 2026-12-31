#!/usr/bin/env python3
"""Offline unit & negative security tests for the Hagemi IME Windows Installer (MSI) pipeline."""

from __future__ import annotations

import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import build_msi_installer as bmi


def make_minimal_pe(arch: str, is_dll: bool) -> bytes:
    """Build a minimal valid PE32 (x86) or PE32+ (x64) header for offline PE parser tests."""
    dos = bytearray(0x80)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 0x80)
    machine = 0x8664 if arch == "x64" else 0x014C
    magic = 0x020B if arch == "x64" else 0x010B
    characteristics = 0x2002 if is_dll else 0x0002
    pe = bytearray(0x40)
    pe[0:4] = b"PE\x00\x00"
    struct.pack_into("<H", pe, 4, machine)
    struct.pack_into("<H", pe, 22, characteristics)
    struct.pack_into("<H", pe, 24, magic)
    return bytes(dos + pe)


def populate_synthetic_generation(root: Path) -> None:
    """Create a realistic synthetic 92-member-like source directory including legacy first_run files."""
    files: dict[str, bytes] = {
        "x64/HagemiIMEx64.dll": make_minimal_pe("x64", True),
        "x64/WeaselServer.exe": make_minimal_pe("x64", False),
        "x64/WeaselDeployer.exe": make_minimal_pe("x64", False),
        "x64/hagemi_worker.exe": make_minimal_pe("x64", False),
        "x64/rime.dll": make_minimal_pe("x64", True),
        "x64/WinSparkle.dll": make_minimal_pe("x64", True),
        "x86/HagemiIME.dll": make_minimal_pe("x86", True),
        "x86/rime.dll": make_minimal_pe("x86", True),
        "x86/WinSparkle.dll": make_minimal_pe("x86", True),
        "x86/WeaselServer.exe": make_minimal_pe("x86", False),
        "x86/WeaselDeployer.exe": make_minimal_pe("x86", False),
        "x64/data/default.yaml": b"config_version: '0.40'\n",
        "x64/data/weasel.yaml": b"config_version: '0.18'\n",
        "x64/data/opencc/t2s.json": b'{"name":"t2s"}\n',
        "licenses/WEASEL_GPL-3.0.txt": b"GNU GENERAL PUBLIC LICENSE Version 3\n",
        "licenses/RIME_LIBRARY_LICENSE.txt": b"BSD-3-Clause\n",
        # Legacy generation artifacts that must be stripped when staging for MSI:
        "generation.manifest": b"HAGEMI-GENERATION-1\n",
        "x64/HagemiIME-FirstRun.exe": make_minimal_pe("x64", False),
        "x64/first_run/enable_installed_tip.ps1": b"# legacy\n",
        "x64/first_run/initialize_rime_defaults.ps1": b"# legacy\n",
    }
    for rel, content in files.items():
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(content)


class MsiInstallerTests(unittest.TestCase):
    def test_verify_real_lock_and_upgrade_code_sync(self) -> None:
        lock = bmi.load_and_verify_lock(bmi.DEFAULT_LOCK_PATH, REPO_ROOT)
        self.assertEqual(lock["pinned_version"], "5.0.2")
        self.assertEqual(len(lock["packages"]), 3)
        self.assertFalse(lock["production_release_ready"])

    def test_lock_rejects_tampering_and_duplicate_keys(self) -> None:
        original = json.loads(bmi.DEFAULT_LOCK_PATH.read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory(prefix="hagemi-msi-lock-") as tmp:
            bad = Path(tmp) / "bad.lock.json"

            # Tampered SHA-256 format
            tampered = json.loads(json.dumps(original))
            tampered["packages"][0]["sha256"] = "not-a-hash"
            bad.write_text(json.dumps(tampered), encoding="utf-8")
            with self.assertRaises(bmi.MsiBuildError):
                bmi.load_and_verify_lock(bad, REPO_ROOT)

            # Version drift
            drifted = json.loads(json.dumps(original))
            drifted["packages"][1]["version"] = "5.0.3"
            bad.write_text(json.dumps(drifted), encoding="utf-8")
            with self.assertRaises(bmi.MsiBuildError):
                bmi.load_and_verify_lock(bad, REPO_ROOT)

            # Duplicate JSON key
            raw = bmi.DEFAULT_LOCK_PATH.read_text(encoding="utf-8")
            dup = raw.replace('"schema_version": 1,', '"schema_version": 1, "schema_version": 1,', 1)
            bad.write_text(dup, encoding="utf-8")
            with self.assertRaises(bmi.MsiBuildError):
                bmi.load_and_verify_lock(bad, REPO_ROOT)

    def test_version_validation(self) -> None:
        self.assertEqual(bmi.validate_msi_version("0.1.0"), (0, 1, 0))
        self.assertEqual(bmi.validate_msi_version("255.255.65535"), (255, 255, 65535))
        for bad in ("0.0.0", "256.0.0", "0.256.0", "0.1.65536", "0.1", "0.1.0-rc1", "v0.1.0"):
            with self.assertRaises(bmi.MsiBuildError, msg=f"Should reject {bad}"):
                bmi.validate_msi_version(bad)

    def test_stage_and_generate_deterministic_wix_project(self) -> None:
        with tempfile.TemporaryDirectory(prefix="hagemi-msi-e2e-") as tmp:
            t = Path(tmp)
            src = t / "src"
            populate_synthetic_generation(src)
            launcher = t / "HagemiIME-Launcher.exe"
            launcher.write_bytes(make_minimal_pe("x64", False))
            ca_dll = t / "HagemiMsiActions.dll"
            ca_dll.write_bytes(make_minimal_pe("x64", True))

            staged = t / "staged"
            info = bmi.stage_msi_payload(src, launcher, staged, "0.1.0")
            self.assertEqual(info["version"], "0.1.0")
            # Legacy first_run & generation.manifest must be gone
            self.assertFalse((staged / "generation.manifest").exists())
            self.assertFalse((staged / "x64" / "HagemiIME-FirstRun.exe").exists())
            self.assertFalse((staged / "x64" / "first_run").exists())
            self.assertTrue((staged / "x64" / "HagemiIME-Launcher.exe").is_file())
            self.assertTrue((staged / "payload-manifest.json").is_file())

            proj1 = t / "proj1"
            proj2 = t / "proj2"
            r1 = bmi.generate_wix_project(staged, ca_dll, "0.1.0", proj1, "zh-CN", REPO_ROOT)
            r2 = bmi.generate_wix_project(staged, ca_dll, "0.1.0", proj2, "zh-CN", REPO_ROOT)
            self.assertEqual(r1["component_count"], r2["component_count"])

            # Generated Files.wxs must be byte-identical across runs (stable Component GUIDs)
            files_xml_1 = (proj1 / "Files.wxs").read_text(encoding="utf-8")
            files_xml_2 = (proj2 / "Files.wxs").read_text(encoding="utf-8")
            self.assertEqual(files_xml_1, files_xml_2)

            # Verify Product.wxs contract
            prod_xml = (proj1 / "Product.wxs").read_text(encoding="utf-8")
            ET.fromstring(prod_xml)
            ET.fromstring(files_xml_1)
            for required_token in (
                f'UpgradeCode="{bmi.UPGRADE_CODE}"',
                'Schedule="afterInstallInitialize"',
                'Scope="perMachine"',
                'Property Id="ARPNOMODIFY" Value="1"',
                'Property Id="MSIRESTARTMANAGERCONTROL" Value="Disable"',
                'StandardDirectory Id="ProgramFiles64Folder"',
                'Directory Id="INSTALLFOLDER" Name="HagemiIME"',
                'ui:WixUI Id="WixUI_FeatureTree"',
                'DllEntry="WixShellExec"',
                'BinaryRef="Wix4UtilCA_X64"',
                'DllEntry="HagemiStopProductRuntime"',
                'DllEntry="HagemiRegisterTsf"',
                'DllEntry="HagemiRollbackRegisterTsf"',
                'DllEntry="HagemiUnregisterTsf"',
                'DllEntry="HagemiRollbackUnregisterTsf"',
                'REMOVE=&quot;ALL&quot; AND NOT UPGRADINGPRODUCTCODE',
                'Feature Id="AutoStartFeature"',
            ):
                self.assertIn(required_token, prod_xml, f"Missing token: {required_token}")
            for shortcut_token in (
                'Shortcut Id="ShortcutLaunchHagemi"',
                'Shortcut Id="ShortcutDeployHagemi"',
                'Shortcut Id="ShortcutQuitHagemi"',
            ):
                self.assertIn(shortcut_token, files_xml_1, f"Missing shortcut token: {shortcut_token}")

            # Verify NO legacy active/ wrapper or runtime-ready.v1 leaks into MSI
            self.assertNotIn("runtime-ready.v1", prod_xml)
            self.assertNotIn("active\\", prod_xml)
            self.assertNotIn("HagemiIME-FirstRun.exe", files_xml_1)

            # Verify License.rtf contains valid RTF header and GPL-3.0 text
            rtf = (proj1 / "License.rtf").read_text(encoding="ascii")
            self.assertTrue(rtf.startswith("{\\rtf1"))
            self.assertIn("GNU GENERAL PUBLIC LICENSE", rtf)

    def test_negative_payload_and_custom_action_guards(self) -> None:
        with tempfile.TemporaryDirectory(prefix="hagemi-msi-neg-") as tmp:
            t = Path(tmp)
            src = t / "src"
            populate_synthetic_generation(src)
            launcher = t / "HagemiIME-Launcher.exe"
            launcher.write_bytes(make_minimal_pe("x64", False))
            ca_dll = t / "HagemiMsiActions.dll"
            ca_dll.write_bytes(make_minimal_pe("x64", True))

            staged = t / "staged"
            bmi.stage_msi_payload(src, launcher, staged, "0.1.0")

            # 1. Wrong architecture in x64/HagemiIMEx64.dll
            bad_arch = t / "bad_arch"
            bmi.shutil.copytree(staged, bad_arch)
            (bad_arch / "x64" / "HagemiIMEx64.dll").write_bytes(make_minimal_pe("x86", True))
            with self.assertRaises(bmi.MsiBuildError):
                bmi.audit_flat_payload(bad_arch)

            # 2. EXE masquerading as DLL
            bad_kind = t / "bad_kind"
            bmi.shutil.copytree(staged, bad_kind)
            (bad_kind / "x64" / "HagemiIMEx64.dll").write_bytes(make_minimal_pe("x64", False))
            with self.assertRaises(bmi.MsiBuildError):
                bmi.audit_flat_payload(bad_kind)

            # 3. Forbidden legacy active/ directory
            bad_legacy = t / "bad_legacy"
            bmi.shutil.copytree(staged, bad_legacy)
            (bad_legacy / "active").mkdir()
            (bad_legacy / "active" / "stale.txt").write_bytes(b"stale")
            with self.assertRaises(bmi.MsiBuildError):
                bmi.audit_flat_payload(bad_legacy)

            # 4. Forbidden test/PDB file
            bad_pdb = t / "bad_pdb"
            bmi.shutil.copytree(staged, bad_pdb)
            (bad_pdb / "x64" / "WeaselServer.pdb").write_bytes(b"pdb")
            with self.assertRaises(bmi.MsiBuildError):
                bmi.audit_flat_payload(bad_pdb)

            # 5. Missing required license
            bad_lic = t / "bad_lic"
            bmi.shutil.copytree(staged, bad_lic)
            (bad_lic / "licenses" / "WEASEL_GPL-3.0.txt").unlink()
            with self.assertRaises(bmi.MsiBuildError):
                bmi.audit_flat_payload(bad_lic)

            # 6. Wrong custom action DLL arch (x86 instead of x64)
            bad_ca = t / "bad_ca.dll"
            bad_ca.write_bytes(make_minimal_pe("x86", True))
            with self.assertRaises(bmi.MsiBuildError):
                bmi.generate_wix_project(staged, bad_ca, "0.1.0", t / "out_bad_ca", "zh-CN", REPO_ROOT)

            # 7. Refuses overwriting existing stage destination
            with self.assertRaises(bmi.MsiBuildError):
                bmi.stage_msi_payload(src, launcher, staged, "0.1.0")

    def test_stage_simplified_base_overlay(self) -> None:
        with tempfile.TemporaryDirectory(prefix="hagemi-msi-simp-") as tmp:
            t = Path(tmp)
            src = t / "src"
            populate_synthetic_generation(src)
            # Legacy files that must be replaced when simplified base is overlaid
            (src / "x64" / "data" / "luna_pinyin.schema.yaml").write_bytes(b"schema:\n  schema_id: luna_pinyin\n")
            (src / "x64" / "data" / "essay.txt").write_bytes(b"legacy\t1\n")

            simp = t / "simp"
            simp.mkdir()
            for fname in bmi.SIMPLIFIED_BASE_REQUIRED_FILES:
                (simp / fname).write_bytes(f"# {fname}\n".encode("utf-8"))
            (simp / "hagemi_modern_curated.dict.yaml").write_bytes(b"---\nname: hagemi_modern_curated\n...\n")

            launcher = t / "HagemiIME-Launcher.exe"
            launcher.write_bytes(make_minimal_pe("x64", False))
            en_dir = t / "en_dict"
            en_dir.mkdir()
            (en_dir / "hagemi_english.dict.yaml").write_bytes(b"---\nname: hagemi_english\n...\nhello\thello\t500\n")
            (en_dir / "hagemi_english.schema.yaml").write_bytes(b"schema:\n  schema_id: hagemi_english\n")

            staged = t / "staged"
            info = bmi.stage_msi_payload(
                src, launcher, staged, "0.1.2",
                simplified_base_dir=simp, english_dict_dir=en_dir, repo_root=REPO_ROOT,
            )
            self.assertEqual(info["dictionary_base"], "hagemi_pinyin_simp")
            self.assertEqual(info["english_dict"], "hagemi_english")
            self.assertFalse((staged / "x64" / "data" / "luna_pinyin.schema.yaml").exists())
            self.assertFalse((staged / "x64" / "data" / "essay.txt").exists())
            self.assertTrue((staged / "x64" / "data" / "weasel.yaml").is_file())
            weasel_text = (staged / "x64" / "data" / "weasel.yaml").read_text(encoding="utf-8")
            for ui_tok in (
                "color_scheme: hagemi_fluent_light",
                "color_scheme_dark: hagemi_fluent_dark",
                "horizontal: true",
                "type: horizontal",
                "inline_preedit: true",
                'label_format: "%s"',
                "hover_type: hilite",
                "hagemi_fluent_light:",
                "hagemi_fluent_dark:",
            ):
                self.assertIn(ui_tok, weasel_text, f"Missing Fluent UI token in weasel.yaml: {ui_tok}")
            self.assertTrue((staged / "x64" / "data" / "opencc" / "t2s.json").is_file())
            self.assertTrue((staged / "x64" / "data" / "hagemi_pinyin_simp.schema.yaml").is_file())
            self.assertTrue((staged / "x64" / "data" / "zh-hans-t-essay-bgw.gram").is_file())
            self.assertTrue((staged / "x64" / "data" / "hagemi_modern_curated.dict.yaml").is_file())
            self.assertTrue((staged / "x64" / "data" / "hagemi_english.dict.yaml").is_file())
            self.assertTrue((staged / "x64" / "data" / "hagemi_english.schema.yaml").is_file())
            self.assertTrue((staged / "licenses" / bmi.SIMPLIFIED_BASE_LICENSE_NAME).is_file())
            self.assertTrue((staged / "licenses" / bmi.ENGLISH_DICT_LICENSE_NAME).is_file())

            manifest = json.loads((staged / "payload-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["dictionary_base"], "hagemi_pinyin_simp")
            self.assertEqual(manifest["english_dict"], "hagemi_english")

            # Missing required simplified file must fail closed
            (simp / "zh-hans-t-essay-bgw.gram").unlink()
            with self.assertRaises(bmi.MsiBuildError):
                bmi.stage_msi_payload(
                    src, launcher, t / "staged_bad", "0.1.2", simplified_base_dir=simp, repo_root=REPO_ROOT
                )
            # Missing required English file must fail closed
            (en_dir / "hagemi_english.schema.yaml").unlink()
            with self.assertRaises(bmi.MsiBuildError):
                bmi.stage_msi_payload(
                    src, launcher, t / "staged_bad_en", "0.1.2", english_dict_dir=en_dir, repo_root=REPO_ROOT
                )


if __name__ == "__main__":
    unittest.main()
