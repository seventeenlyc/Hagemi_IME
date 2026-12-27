import importlib.util
import pathlib
import struct
import tempfile
import unittest
import zipfile
import json
import os
import hashlib
from unittest import mock

spec=importlib.util.spec_from_file_location("package_release_preview",
    pathlib.Path(__file__).resolve().parents[1]/"scripts"/"package_release_preview.py")
m=importlib.util.module_from_spec(spec); spec.loader.exec_module(m)

def pe_stub(machine):
    body=bytearray(128); body[0:2]=b"MZ"; struct.pack_into("<I",body,0x3c,0x40)
    body[0x40:0x44]=b"PE\0\0"; struct.pack_into("<H",body,0x44,machine)
    return body

class PackageTests(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        root=pathlib.Path(self.temp.name).resolve(strict=True)
        self.repo=root/"repo"; self.native=root/"native"; self.dest=root/"dest"
        for x in [self.repo,self.native,self.dest]: x.mkdir()
        for rel in m.ROOT_FILES+m.WIN32_FILES:
            p=self.native/rel; p.parent.mkdir(parents=True,exist_ok=True)
            p.write_bytes(pe_stub(min(m.PE_MACHINES[rel])) if rel in m.PE_MACHINES else b"fixture")
        for rel in m.REPO_FILES: (self.repo/rel).write_text("fixture",encoding="utf-8")
        (self.native/"data").mkdir()
        for name in ["default.yaml","weasel.yaml"]: (self.native/"data"/name).write_text("fixture")
        (self.native/"HagemiTsfRegistrationSmoke.exe").write_text("not distributed")
        (self.native/"WeaselServer.pdb").write_text("debug")
        (self.native/"install.bat").write_text("not distributed")
        (self.native/"WeaselSetup.exe").write_bytes(pe_stub(0x014C))
        self.sha="a"*64
    def tearDown(self): self.temp.cleanup()
    def package(self): return m.package(self.repo,self.native,self.dest,self.sha)
    def static_report(self):
        for i in range(66):
            (self.native/"data"/f"test-{i:02}.yaml").write_bytes(b"fixture")
        entries=[]
        for name, path in m.data_files(self.native):
            data=path.read_bytes()
            entries.append({"source":name,"target":"x64/"+name,"size":len(data),
                            "sha256":hashlib.sha256(data).hexdigest()})
        report={"static_data_only":True,"license_payload_verified":False,"assets":entries}
        path=self.dest.parent/"data-report.json"
        path.write_text(json.dumps(report),encoding="utf-8")
        return path,report
    def test_static_report_bound_to_exact_archive_bytes(self):
        path,report=self.static_report()
        result=m.package(self.repo,self.native,self.dest,self.sha,path)
        with zipfile.ZipFile(result) as archive:
            info=json.loads(archive.read("BUILD_INFO.json"))
            self.assertEqual(info["static_data_report_sha256"],hashlib.sha256(path.read_bytes()).hexdigest())
            for record in report["assets"]:
                raw=archive.read(record["source"])
                self.assertEqual((len(raw),hashlib.sha256(raw).hexdigest()),(record["size"],record["sha256"]))
    def test_static_report_rejects_same_size_mutation_and_extra_path(self):
        path,_=self.static_report()
        f=self.native/"data"/"default.yaml"
        f.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError,"byte mismatch"):
            m.package(self.repo,self.native,self.dest,self.sha,path)
        self.assertEqual(list(self.dest.iterdir()),[])
        f.write_bytes(b"fixture")
        (self.native/"data"/"extra.yaml").write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError,"actual input paths"):
            m.package(self.repo,self.native,self.dest,self.sha,path)
        self.assertEqual(list(self.dest.iterdir()),[])
    def test_static_report_strict_contract(self):
        path,good=self.static_report()
        for change in ({"static_data_only":"true"},{"license_payload_verified":"false"},
                       {"assets":{"Count":68}},{"assets":good["assets"][:-1]}):
            with self.subTest(change=list(change)):
                path.write_text(json.dumps({**good,**change}),encoding="utf-8")
                with self.assertRaisesRegex(ValueError,"report contract"):
                    m.package(self.repo,self.native,self.dest,self.sha,path)
        missing=dict(good)
        missing.pop("license_payload_verified")
        path.write_text(json.dumps(missing),encoding="utf-8")
        with self.assertRaisesRegex(ValueError,"report contract"):
            m.package(self.repo,self.native,self.dest,self.sha,path)
        self.assertEqual(list(self.dest.iterdir()),[])
    def test_static_report_rejects_duplicate_and_invalid_member(self):
        path,good=self.static_report()
        for invalid in ({"size":True},{"sha256":"not-a-digest"},{"target":"other.yaml"},
                        {"source":good["assets"][1]["source"],"target":good["assets"][1]["target"]}):
            report={**good,"assets":[{**good["assets"][0],**invalid},*good["assets"][1:]]}
            path.write_text(json.dumps(report),encoding="utf-8")
            with self.assertRaisesRegex(ValueError,"report member"):
                m.package(self.repo,self.native,self.dest,self.sha,path)
        path.write_text('{"static_data_only":true,"static_data_only":true}',encoding="utf-8")
        with self.assertRaisesRegex(ValueError,"Duplicate static"):
            m.package(self.repo,self.native,self.dest,self.sha,path)
        self.assertEqual(list(self.dest.iterdir()),[])
    def test_package_allowlist_and_manifest(self):
        result=self.package()
        with zipfile.ZipFile(result) as z:
            names=z.namelist()
            self.assertIn("WeaselServer.exe",names)
            self.assertIn("data/default.yaml",names)
            self.assertIn("Source/LICENSE",names)
            self.assertNotIn("HagemiTsfRegistrationSmoke.exe",names)
            self.assertNotIn("WeaselServer.pdb",names)
            self.assertNotIn("install.bat",names)
            self.assertNotIn("WeaselSetup.exe",names)
            info=json.loads(z.read("BUILD_INFO.json"))
            self.assertEqual(info["commit"],self.sha)
            self.assertFalse(info["installation_performed"])
            self.assertEqual(info["pe_machine"]["weasel.dll"],"0x014C")
            self.assertEqual(info["pe_machine"]["weaselx64.dll"],"0x8664")
            self.assertEqual(z.testzip(),None)
    def test_deterministic_zip_and_exact_member_digests(self):
        first=self.package()
        first_bytes=first.read_bytes()
        first.unlink()
        for root in (self.native,self.repo):
            for p in root.rglob("*"):
                if p.is_file(): os.utime(p,(1700000000,1700000000))
        result=self.package()
        self.assertEqual(first_bytes,result.read_bytes())
        with zipfile.ZipFile(result) as archive:
            manifest=json.loads(archive.read("BUILD_INFO.json"))["file_sha256"]
            for name,digest in manifest.items():
                self.assertEqual(hashlib.sha256(archive.read(name)).hexdigest(),digest)
                self.assertEqual(archive.getinfo(name).date_time,(1980,1,1,0,0,0))

    def test_validation_failure_never_leaves_partial_archive(self):
        with mock.patch.object(m,"deterministic_entry",side_effect=RuntimeError("simulated failure")):
            with self.assertRaises(RuntimeError): self.package()
        self.assertEqual(list(self.dest.iterdir()),[])

    def test_missing_binary_fails_before_zip(self):
        (self.native/"weasel.dll").unlink()
        with self.assertRaises(ValueError): self.package()
        self.assertEqual(list(self.dest.iterdir()),[])
    def test_wrong_arch_fails(self):
        (self.native/"weaselx64.dll").write_bytes(pe_stub(0x014C))
        with self.assertRaisesRegex(ValueError,"Unexpected PE machine"): self.package()
        self.assertEqual(list(self.dest.iterdir()),[])
    def test_empty_data_fails(self):
        (self.native/"data"/"default.yaml").write_bytes(b"")
        with self.assertRaises(ValueError): self.package()
    def test_refuse_overwrite(self):
        self.package()
        with self.assertRaisesRegex(ValueError,"overwrite"): self.package()
    def test_commit_validation(self):
        self.sha="../invalid"
        with self.assertRaisesRegex(ValueError,"commit SHA"): self.package()
    @unittest.skipUnless(hasattr(pathlib.Path,"symlink_to"),"symlinks unavailable")
    def test_linked_data_rejected(self):
        target=self.repo/"LICENSE"
        try: (self.native/"data"/"escape").symlink_to(target)
        except OSError: self.skipTest("symlinks not available")
        with self.assertRaises(ValueError): self.package()

if __name__=="__main__": unittest.main()
