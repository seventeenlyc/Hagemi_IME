import copy
import hashlib
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from verify_installer_data import expected_inventory, load_lock, verify_data
from prepare_native_dependencies import DEFAULT_RECIPES, DEFAULT_SCHEMA_PROJECTION, DEFAULT_SCHEMA_IDS, project_default_schema, validate_default_schema_list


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
        for i, name in enumerate(DEFAULT_RECIPES):
            if i == 0:
                self.native["rime_recipes"][0]["repo"] = "rime/rime-" + name
                self.prod["recipe_licenses"][0]["repo"] = "rime/rime-" + name
            else:
                filename = name + ".yaml"
                (self.root / "data" / filename).write_bytes(raw)
                self.native["rime_recipes"].append({"repo": "rime/rime-" + name, "commit": "b" * 40,
                    "files": [{"path": filename, "blob": blob(raw), "size": len(raw)}]})
                self.prod["recipe_licenses"].append({"repo": "rime/rime-" + name, "commit": "b" * 40,
                    "license": [{"name": "LICENSE", "sha": "d" * 40, "size": 24}]})
        self.upstream = {"commit": "c" * 40}

    def run_verify(self):
        return verify_data(self.root, self.native, self.prod, self.upstream)

    def test_exact_and_readonly(self):
        before = {p.relative_to(self.root): (p.read_bytes(), p.stat().st_mtime_ns)
                  for p in self.root.rglob("*") if p.is_file()}
        report = self.run_verify()
        self.assertEqual(len(report["assets"]), 11)
        self.assertTrue(report["static_data_only"])
        self.assertFalse(report["license_payload_verified"])
        self.assertIn("x64/data/default.yaml", [entry["target"] for entry in report["assets"]])
        self.assertEqual(report, self.run_verify())
        after = {p.relative_to(self.root): (p.read_bytes(), p.stat().st_mtime_ns)
                 for p in self.root.rglob("*") if p.is_file()}
        self.assertEqual(before, after)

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
        with self.assertRaisesRegex(ValueError, "duplicate"):
            self.run_verify()
        for bad in ("../escape.yaml", "NUL.yaml", "a/b.yaml", "test.exe",
                    "foo.custom.yaml", "foo.recipe.yaml", "recipe.yaml", "a"*256+".yaml"):
            with self.subTest(bad=bad):
                self.native = copy.deepcopy(original)
                self.native["rime_recipes"][0]["files"].append(
                    {"path": bad, "blob": "a" * 40, "size": 1})
                with self.assertRaisesRegex(ValueError, "path"):
                    self.run_verify()

    def test_duplicate_recipe_and_empty_files(self):
        original_native, original_prod = copy.deepcopy(self.native), copy.deepcopy(self.prod)
        duplicate = copy.deepcopy(self.native["rime_recipes"][0])
        duplicate["commit"] = "e" * 40
        duplicate["files"] = []
        self.native["rime_recipes"].append(duplicate)
        lic = copy.deepcopy(self.prod["recipe_licenses"][0])
        lic["commit"] = duplicate["commit"]
        self.prod["recipe_licenses"].append(lic)
        with self.assertRaisesRegex(ValueError, "recipe"):
            self.run_verify()
        self.native, self.prod = original_native, original_prod
        self.native["rime_recipes"][0]["files"] = []
        with self.assertRaisesRegex(ValueError, "recipe"):
            self.run_verify()

    def test_ancestor_link(self):
        with tempfile.TemporaryDirectory() as path:
            directory = pathlib.Path(path)
            alias = directory / "alias"
            # target parent of the fixture output, leaving the leaf itself ordinary
            if os.name == "nt":
                subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(alias),
                                str(self.root.parent)], check=True, capture_output=True)
                try:
                    with self.assertRaisesRegex(ValueError, "linked"):
                        verify_data(alias / self.root.name, self.native, self.prod, self.upstream)
                finally:
                    alias.rmdir()
            else:
                alias.symlink_to(self.root.parent, target_is_directory=True)
                with self.assertRaisesRegex(ValueError, "linked"):
                    verify_data(alias / self.root.name, self.native, self.prod, self.upstream)

    def test_parent_traversal(self):
        with self.assertRaisesRegex(ValueError, "path"):
            verify_data(self.root / ".." / self.root.name, self.native, self.prod, self.upstream)

    def test_output_link(self):
        with tempfile.TemporaryDirectory() as path:
            alias = pathlib.Path(path) / "output"
            if os.name == "nt":
                subprocess.run(["cmd.exe", "/d", "/c", "mklink", "/J", str(alias),
                                str(self.root)], check=True, capture_output=True)
                try:
                    with self.assertRaisesRegex(ValueError, "linked"):
                        verify_data(alias, self.native, self.prod, self.upstream)
                finally:
                    alias.rmdir()
            else:
                alias.symlink_to(self.root, target_is_directory=True)
                with self.assertRaisesRegex(ValueError, "linked"):
                    verify_data(alias, self.native, self.prod, self.upstream)

    def test_hardlink(self):
        file = self.root / "data/default.yaml"
        file.unlink()
        try:
            os.link(self.root / "data/weasel.yaml", file)
        except OSError:
            self.skipTest("hardlinks unavailable")
        with self.assertRaisesRegex(ValueError, "linked"):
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

    def test_pinned_default_projection_and_closed_schema_list(self):
        raw = (ROOT / "tests/fixtures/rime-prelude-f841557-default.yaml").read_bytes()
        native = load_lock(ROOT / "native-dependencies.lock.json")
        production = load_lock(ROOT / "installer/production_data.lock.json")
        available = {f["path"] for r in native["rime_recipes"] for f in r["files"]}
        projected = project_default_schema(raw, available)
        self.assertEqual(projected, raw.replace(b"  - schema: quick5\n", b"", 1))
        self.assertEqual(hashlib.sha256(projected).hexdigest(), production["default_schema_projection"]["output_sha256"])
        self.assertEqual(len(projected), DEFAULT_SCHEMA_PROJECTION["output_size"])
        with self.assertRaisesRegex(ValueError, "packaged schemas"):
            project_default_schema(raw, available - {"luna_pinyin.schema.yaml"})
        with self.assertRaisesRegex(ValueError, "source mismatch"):
            project_default_schema(raw + b"\n", available)
        with self.assertRaisesRegex(ValueError, "packaged schemas"):
            validate_default_schema_list(raw, available)
        self.assertEqual(len(DEFAULT_SCHEMA_IDS), 5)
        with self.assertRaisesRegex(ValueError, "projection lock mismatch"):
            invalid = copy.deepcopy(production)
            del invalid["default_schema_projection"]
            expected_inventory(native, invalid, load_lock(ROOT / "upstream.lock.json"))

    def test_repository_locks_are_consistent(self):
        entries = expected_inventory(load_lock(ROOT / "native-dependencies.lock.json"),
                                     load_lock(ROOT / "installer/production_data.lock.json"),
                                     load_lock(ROOT / "upstream.lock.json"))
        self.assertEqual(len(entries), 68)
        self.assertEqual(sum(x["path"].startswith("data/opencc/") for x in entries), 38)


if __name__ == "__main__":
    unittest.main()
