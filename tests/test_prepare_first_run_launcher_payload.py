"""Synthetic payload transform/PE negatives; no real installation or execution."""
import struct
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"scripts"))
import prepare_first_run_launcher_payload as launcher
import build_real_nsis_payload as payload
import test_prepare_first_run_payload as fixture
from test_installer_package_slice import build_synthetic_pe

def exe(arch="x64",imports=None,delay=None,flags=2):
    raw=bytearray(build_synthetic_pe(arch,imports or ["kernel32.dll"],delay))
    off,=struct.unpack_from("<I",raw,0x3c)
    struct.pack_into("<H",raw,off+22,flags)
    return bytes(raw)

class LauncherPayloadTests(unittest.TestCase):
    def setUp(self):
        self.f=fixture.CandidateTests()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.repo=self.f.repo
        for path in launcher.SOURCES:
            file=self.repo/path
            file.parent.mkdir(parents=True,exist_ok=True)
            file.write_bytes(("# fixture "+path+"\n").encode())
        fixture.run_git(self.repo,"add",".")
        fixture.run_git(self.repo,"commit","-m","launcher fixture sources")
        self.f.commit=fixture.run_git(self.repo,"rev-parse","HEAD").strip().decode()
        self.launcher=self.f.root/"build"/"Release"/launcher.LAUNCHER
        self.launcher.parent.mkdir(parents=True)
        self.launcher.write_bytes(exe())
        self.sha=launcher.first.digest(self.launcher.read_bytes())

    def run_prepare(self):
        return launcher.prepare(self.f.zip,self.f.zip_sha,self.f.commit,self.repo,self.repo,
                                self.launcher,self.sha,self.f.dest)
    def check_fail(self):
        with patch.object(launcher.first.pig,"prepare_staging",side_effect=self.f.fake_stage) as m:
            with self.assertRaises(ValueError): self.run_prepare()
            m.assert_not_called()
        self.assertFalse(self.f.dest.exists())

    def test_exact_91_entries(self):
        with patch.object(launcher.first.pig,"prepare_staging",side_effect=self.f.fake_stage):
            report=self.run_prepare()
        _,rows=payload.read_manifest(self.f.dest,report["candidate_manifest_sha256"])
        self.assertEqual(len(rows),91)
        self.assertEqual(len(report["first_run_modules"]),5)
        self.assertEqual(report["launcher"]["pe"]["arch"],"x64")
        self.assertEqual((self.f.dest/"x64"/launcher.LAUNCHER).read_bytes(),self.launcher.read_bytes())
        self.assertEqual((self.f.dest/"x64/first_run/enable_installed_tip.ps1").read_bytes(),
                         (self.repo/launcher.WRAPPER).read_bytes())
        self.assertFalse(report["production_release_ready"])
        self.assertFalse(report["first_run_executed"])
        self.assertFalse(report["loader_closure_verified"])
        self.assertFalse((self.f.dest/"x64/profile_tree_test.exe").exists())

    def test_dirty_wrapper(self):
        (self.repo/launcher.WRAPPER).write_bytes(b"changed")
        self.check_fail()

    def test_untracked_header(self):
        (self.repo/"native/first_run/untracked.hpp").write_bytes(b"unexpected")
        self.check_fail()

    def test_wrong_binary_digest(self):
        self.sha="0"*64
        self.check_fail()

    def test_wrong_arch_or_dll(self):
        for raw in (exe("x86"),exe(flags=0x2002)):
            with self.subTest(raw=raw[:10]):
                self.launcher.write_bytes(raw)
                self.sha=launcher.first.digest(raw)
                self.check_fail()

    def test_external_or_debug_msvc_import(self):
        for raw in (exe(imports=["arbitrary.dll"]),exe(delay=["vcruntime140d.dll"]),
                    exe(imports=["api-ms-win-core-hagemi-fake-l1-1-0.dll"]),
                    exe(delay=["api-ms-win-crt-hagemi-fake-l1-1-0.dll"])):
            with self.subTest(raw=raw[:10]):
                self.launcher.write_bytes(raw)
                self.sha=launcher.first.digest(raw)
                self.check_fail()

    def test_replaced_filename_rejected(self):
        p=self.launcher.with_name("first_run_profile_tree_test.exe")
        self.launcher.rename(p)
        self.launcher=p
        self.check_fail()

    def test_existing_destination_untouched(self):
        self.f.dest.mkdir()
        sentinel=self.f.dest/"sentinel"
        sentinel.write_bytes(b"preserve")
        self.check_fail_existing(sentinel)

    def check_fail_existing(self,sentinel):
        with patch.object(launcher.first.pig,"prepare_staging",side_effect=self.f.fake_stage) as m:
            with self.assertRaises(ValueError): self.run_prepare()
            m.assert_not_called()
        self.assertEqual(sentinel.read_bytes(),b"preserve")

if __name__=="__main__":
    unittest.main(verbosity=2)
