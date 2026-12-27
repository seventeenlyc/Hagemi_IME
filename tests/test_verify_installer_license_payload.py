import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import verify_installer_license_payload as v


class LicensePayloadTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve(strict=True)
        for source in [entry[1] for entry in v.TEXTS] + [
            "installer/production_data.lock.json", "native-dependencies.lock.json", "upstream.lock.json"
        ]:
            target = self.root / source
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / source, target)

    def test_exact_text_and_recipe_mapping(self):
        result = v.verify_license_payload(self.root)
        self.assertFalse(result["complete_distribution_verified"])
        self.assertFalse(result["corresponding_source_verified"])
        self.assertEqual(len(result["assets"]), 6)
        self.assertEqual(len({x["target"] for x in result["assets"]}), 6)
        self.assertEqual(len(result["recipes"]), 7)
        self.assertEqual(sum(len(x["data_targets"]) for x in result["recipes"]), 29)
        self.assertEqual({x["license_target"] for x in result["recipes"]}, {v.TEXTS[1][2]})
        self.assertEqual(result, v.verify_license_payload(self.root))

    def test_same_size_change_and_missing_license_fail(self):
        p = self.root / v.TEXTS[1][1]
        raw = p.read_bytes()
        p.write_bytes(b"X" + raw[1:])
        with self.assertRaisesRegex(ValueError, "license byte digest"):
            v.verify_license_payload(self.root)
        p.unlink()
        with self.assertRaises(OSError):
            v.verify_license_payload(self.root)

    def test_recipe_pin_mismatch_rejected(self):
        p = self.root / "installer/production_data.lock.json"
        data = json.loads(p.read_text(encoding="utf-8"))
        data["recipe_licenses"][0]["license"][0]["sha"] = "a" * 40
        p.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "recipe license source pin"):
            v.verify_license_payload(self.root)

    def test_coordinated_recipe_commit_change_rejected(self):
        for name, key in (("native-dependencies.lock.json", "rime_recipes"),
                          ("installer/production_data.lock.json", "recipe_licenses")):
            p = self.root / name
            data = json.loads(p.read_text(encoding="utf-8"))
            data[key][0]["commit"] = "a" * 40
            p.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "reviewed recipe commit pins"):
            v.verify_license_payload(self.root)

    def test_linked_lock_rejected(self):
        p = self.root / "native-dependencies.lock.json"
        target = self.root / "linked-lock.json"
        p.rename(target)
        try:
            os.link(target, p)
        except OSError:
            self.skipTest("hard link unavailable")
        with self.assertRaisesRegex(ValueError, "linked data member"):
            v.verify_license_payload(self.root)

    def test_archive_pin_change_rejected(self):
        p = self.root / "native-dependencies.lock.json"
        data = json.loads(p.read_text(encoding="utf-8"))
        next(a for a in data["archives"] if a["name"] == "boost_1_84_0.7z")["digest"] = "0" * 64
        p.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "license archive reference mismatch"):
            v.verify_license_payload(self.root)

    def test_linked_license_rejected(self):
        p = self.root / v.TEXTS[1][1]
        target = self.root / "linked-license.txt"
        p.rename(target)
        try:
            os.link(target, p)
        except OSError:
            self.skipTest("hard link unavailable")
        with self.assertRaisesRegex(ValueError, "linked data member"):
            v.verify_license_payload(self.root)

    def test_symlink_license_rejected(self):
        p = self.root / v.TEXTS[1][1]
        target = self.root / "linked-license.txt"
        p.rename(target)
        try:
            p.symlink_to(target)
        except OSError:
            self.skipTest("symlink unavailable")
        with self.assertRaisesRegex(ValueError, "linked data member"):
            v.verify_license_payload(self.root)


if __name__ == "__main__":
    unittest.main()
