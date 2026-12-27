import copy
import hashlib
import json
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from verify_installer_data import expected_inventory, load_lock, verify_data


def blob(raw):
    return hashlib.sha1(f"blob {len(raw)}\0".encode("ascii") + raw).hexdigest()


class InventoryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name)
        (self.root / "data/opencc").mkdir(parents=True)
        raw = b"sample yaml\n"
        opencc = b"synthetic dictionary"
        recipe_paths = ["default.yaml", "essay.txt", "luna_pinyin.schema.yaml"]
        for name in recipe_paths + ["weasel.yaml"]:
            (self.root / "data" / name).write_bytes(raw)
        (self.root / "data/opencc/a.ocd2").write_bytes(opencc)
        self.native = {"schema_version": 1, "archives": [
            {"name": "rime-deps-1.19.0-Windows-msvc-x64.7z", "algorithm": "sha256", "digest": "a" * 64}],
            "rime_recipes": [{"repo": "rime/rime-test", "commit": "b" * 40, "files": [
                {"path": p, "blob": blob(raw), "size": len(raw)} for p in recipe_paths]}]}
        self.prod = {"schema_version": 1, "opencc_archive_sha256": "a" * 64,
                     "weasel": {"commit": "c" * 40, "path": "data/weasel.yaml", "blob": blob(raw), "size": len(raw)},
                     "recipe_licenses": [{"repo": "rime/rime-test", "commit": "b" * 40,
                                          "license": [{"name": "LICENSE", "sha": "d" * 40, "size": 24}]}],
                     "opencc": [{"path": "data/opencc/a.ocd2", "sha256": hashlib.sha256(opencc).hexdigest(),
                                 "size": len(opencc)}]}
        self.upstream = {"commit": "c" * 40}

    def run_verify(self):
        return verify_data(self.root, self.native, self.prod, self.upstream)

    def test_exact_and_readonly(self):
        report = self.run_verify()
        self.assertEqual(len(report["assets"]), 5)
        self.assertTrue(report["static_data_only"])
        self.assertFalse(report["license_payload_verified"])
        self.assertEqual(report["assets"][0]["target"], "x64/data/default.yaml")
        self.assertEqual(report, self.run_verify())

    def test_extra_or_missing_not_packaged(self):
        file = self.root / "data/fixture.txt"
        file.write_text("fixture")
        with self.assertRaisesRegex(ValueError, "inventory mismatch"):
            self.run_verify()
        file.unlink()
        (self.root / "data/essay.txt").unlink()
        with self.assertRaisesRegex(ValueError, "inventory mismatch"):
            self.run_verify()

    def test_changed_same_size_and_bounded(self):
        file = self.root / "data/default.yaml"
        file.write_bytes(b"x" * file.stat().st_size)
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            self.run_verify()
        file.write_bytes(b"x")
        with self.assertRaisesRegex(ValueError, "size"):
            self.run_verify()

    def test_archive_and_license_references(self):
        self.prod["opencc_archive_sha256"] = "f" * 64
        with self.assertRaisesRegex(ValueError, "archive pin"):
            self.run_verify()
        self.prod["opencc_archive_sha256"] = "a" * 64
        self.prod["recipe_licenses"][0]["commit"] = "f" * 40
        with self.assertRaisesRegex(ValueError, "license references"):
            self.run_verify()

    def test_case_collision_and_path_boundaries(self):
        original = copy.deepcopy(self.native)
        self.native["rime_recipes"][0]["files"].append(
            {"path": "Default.yaml", "blob": "a" * 40, "size": 1})
        with self.assertRaises(ValueError):
            self.run_verify()
        self.native = original
        for bad in ("../escape.yaml", "NUL.yaml", "a/b.yaml", "test.exe"):
            with self.subTest(bad=bad):
                self.native["rime_recipes"][0]["files"][0]["path"] = bad
                with self.assertRaises(ValueError):
                    self.run_verify()

    def test_symlink(self):
        file = self.root / "data/default.yaml"
        file.unlink()
        try:
            file.symlink_to(self.root / "data/weasel.yaml")
        except OSError:
            self.skipTest("symlink unavailable")
        with self.assertRaisesRegex(ValueError, "linked"):
            self.run_verify()

    def test_repository_locks_are_consistent(self):
        entries = expected_inventory(load_lock(ROOT / "native-dependencies.lock.json"),
                                     load_lock(ROOT / "installer/production_data.lock.json"),
                                     load_lock(ROOT / "upstream.lock.json"))
        self.assertEqual(len(entries), 68)
        self.assertEqual(sum(x["path"].startswith("data/opencc/") for x in entries), 38)


if __name__ == "__main__":
    unittest.main()
