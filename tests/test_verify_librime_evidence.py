import json
import pathlib
import shutil
import sys
import tempfile
import unittest
ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import verify_librime_evidence as v


class RimeEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name).resolve(strict=True)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        self.lock = v.load_reviewed_lock()
        sources = [v.LOCK_PATH, "native-dependencies.lock.json"]
        sources += [e["repo_evidence"] for e in self.lock["archive_members"]]
        sources += [e["license_path"] for e in self.lock["license_source_references"]]
        for name in sorted(set(sources)):
            p = self.repo / name
            p.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, p)
        self.extracts = {(a, k): self.root / (a + "-" + k) for a in ("x86", "x64") for k in ("core", "deps")}
        for directory in self.extracts.values():
            directory.mkdir()
        for e in self.lock["archive_members"]:
            p = self.extracts[(e["architecture"], e["archive_kind"])] / e["member"]
            p.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(self.repo / e["repo_evidence"], p)

    def test_exact_preview_evidence_and_explicit_limits(self):
        report = v.verify_repo(self.repo)
        self.assertFalse(report["production_release_ready"])
        self.assertFalse(report["complete_corresponding_source_verified"])
        self.assertEqual(report["archive_members"], 14)
        self.assertEqual(report["license_source_references"], 9)
        self.assertEqual(len(v.verify_extracted(self.extracts, self.repo)), 14)

    def test_altered_archive_member_fails(self):
        p = self.extracts[("x86", "core")] / "version-info.txt"
        raw = p.read_bytes()
        p.write_bytes(b"X" + raw[1:])
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            v.verify_extracted(self.extracts, self.repo)

    def test_wrong_archive_cannot_supply_missing_member(self):
        src = self.extracts[("x64", "deps")] / "lib/cmake/leveldb/leveldbConfigVersion.cmake"
        dest = self.extracts[("x64", "core")] / "lib/cmake/leveldb/leveldbConfigVersion.cmake"
        dest.parent.mkdir(parents=True)
        shutil.move(src, dest)
        with self.assertRaises(OSError):
            v.verify_extracted(self.extracts, self.repo)
        self.extracts[("x64", "deps")] = self.extracts[("x64", "core")]
        with self.assertRaisesRegex(ValueError, "separate"):
            v.verify_extracted(self.extracts, self.repo)

    def test_x64_metadata_cannot_substitute_for_x86(self):
        member = "lib/cmake/leveldb/leveldbConfigVersion.cmake"
        src = self.extracts[("x64", "deps")] / member
        dst = self.extracts[("x86", "deps")] / member
        self.assertNotEqual(src.read_bytes(), dst.read_bytes())
        shutil.copyfile(src, dst)
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            v.verify_extracted(self.extracts, self.repo)

    def test_missing_and_altered_license_fail(self):
        p = self.repo / self.lock["license_source_references"][0]["license_path"]
        raw = p.read_bytes()
        p.write_bytes(b"X" + raw[1:])
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            v.verify_repo(self.repo)
        p.unlink()
        with self.assertRaises(OSError):
            v.verify_repo(self.repo)

    def test_lock_and_archive_pin_change_fail(self):
        p = self.repo / "native-dependencies.lock.json"
        raw = p.read_bytes();data = json.loads(raw)
        data["archives"][1]["digest"] = "f" * 64
        p.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "archive pin changed"):
            v.verify_repo(self.repo)
        p.write_bytes(raw)
        lock_file = self.repo / v.LOCK_PATH
        text = lock_file.read_bytes().replace(b'"production_release_ready": false', b'"production_release_ready": true ')
        lock_file.write_bytes(text)
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            v.verify_repo(self.repo)


if __name__ == "__main__":
    unittest.main()
