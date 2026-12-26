"""Offline tests use only uniquely owned temporary directories."""
import importlib.util
import os
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "prepare_native_workspace.py"
spec = importlib.util.spec_from_file_location("prepare_native_workspace", SCRIPT)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

class WorkspaceTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="hagemi-build-workspace-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
    def make_previous(self, data):
        w = self.root / "vendor" / "weasel"
        b = self.root / "build-native-components"
        w.mkdir(parents=True)
        b.mkdir()
        (w / "source.txt").write_text(data, encoding="utf-8")
        (b / "artifact.txt").write_text(data, encoding="utf-8")
    def test_default_and_preflight_preserve(self):
        self.make_previous("old")
        self.assertIsNone(module.prepare(self.root, fresh=True, preflight_only=True))
        with self.assertRaises(ValueError):
            module.prepare(self.root)
        self.assertFalse((self.root / ".hagemi-build-backups").exists())
        self.assertEqual((self.root / "vendor/weasel/source.txt").read_text(), "old")
    def test_repeated_fresh_archives(self):
        self.make_previous("first")
        first = module.prepare(self.root, fresh=True)
        self.assertEqual((first / "weasel/source.txt").read_text(), "first")
        self.assertEqual((first / "build-native-components/artifact.txt").read_text(), "first")
        self.assertFalse((self.root / "vendor/weasel").exists())
        self.assertFalse((self.root / "build-native-components").exists())
        self.make_previous("second")
        second = module.prepare(self.root, fresh=True)
        self.assertNotEqual(first, second)
        self.assertEqual((first / "weasel/source.txt").read_text(), "first")
        self.assertEqual((second / "weasel/source.txt").read_text(), "second")
        self.assertIsNone(module.prepare(self.root, fresh=True))
    def test_regular_file_rejected_without_mutation(self):
        self.make_previous("old")
        b = self.root / "build-native-components"
        (b / "artifact.txt").unlink()
        b.rmdir()
        b.write_text("file")
        with self.assertRaises(ValueError):
            module.prepare(self.root, fresh=True)
        self.assertFalse((self.root / ".hagemi-build-backups").exists())
        self.assertEqual(b.read_text(), "file")
        self.assertTrue((self.root / "vendor/weasel/source.txt").is_file())
    def test_symlink_parent_rejected(self):
        if os.name == "nt":
            self.skipTest("Windows symlink creation requires privileges on some hosts")
        outside = self.root / "ordinary"
        outside.mkdir()
        (outside / "keep").write_text("keep")
        (self.root / "vendor").symlink_to(outside, target_is_directory=True)
        with self.assertRaises(ValueError):
            module.prepare(self.root, fresh=True)
        self.assertEqual((outside / "keep").read_text(), "keep")
    def test_archive_parent_file_rejected(self):
        self.make_previous("old")
        backup=self.root / ".hagemi-build-backups"
        backup.write_text("not a directory")
        with self.assertRaises(ValueError):
            module.prepare(self.root, fresh=True)
        self.assertEqual(backup.read_text(), "not a directory")
        self.assertTrue((self.root / "vendor/weasel/source.txt").is_file())

if __name__ == "__main__":
    unittest.main()
