import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import build_real_nsis_payload as p

def h(raw):
    return hashlib.sha256(raw).hexdigest()

class PayloadTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.src = self.root / "source"
        self.src.mkdir()
        self.out = self.root / "package"
        self.records = []
        for rel, raw in [("x64/weaselx64.dll", b"64-bit demo"), ("x86/weasel.dll", b"32-bit demo"),
                         ("x64/data/demo.yaml", b"test"), ("licenses/lic.txt", b"license")]:
            path = self.src / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(raw)
            self.records.append({"target_path": rel, "sha256": h(raw), "size_bytes": len(raw)})
        self.raw = p.serialize(self.records)
        (self.src / "generation.manifest").write_bytes(self.raw)
        self.target = p.serialize(p.registration_layout(self.records))
    def prepare(self, **kwargs):
        return p.prepare(self.src, self.out, source_digest=kwargs.get("source_digest", h(self.raw)),
                         target_digest=kwargs.get("target_digest", h(self.target)), real=False)
    def test_complete(self):
        result = self.prepare()
        self.assertTrue(result["build_only"])
        for flag in ("installer_executed", "system_registered", "installable_claimed", "complete_distribution_verified",
                     "corresponding_source_verified", "production_release_ready", "public_release_allowed"):
            self.assertIs(result[flag], False)
        self.assertEqual((self.out / "payload/generation.manifest").read_bytes(), self.target)
        self.assertEqual((self.out / "payload/x64/HagemiIMEx64.dll").read_bytes(), b"64-bit demo")
        self.assertFalse((self.out / "payload/x64/weaselx64.dll").exists())
        self.assertEqual((self.out / "payload/x86/HagemiIME.dll").read_bytes(), b"32-bit demo")
        script = (self.out / p.NSI_NAME).read_text()
        self.assertIn("Function .onInit\n  SetErrorLevel 2\n  Abort\nFunctionEnd", script)
        self.assertEqual(sum(line.startswith('  File "') for line in script.splitlines()), len(self.records)+1)
        self.assertNotIn("Exec", script.replace("RequestExecutionLevel", ""))
        self.assertNotIn("WriteReg", script)
    def test_wrong_independent_source_digest(self):
        with self.assertRaises(ValueError):
            self.prepare(source_digest="1"*64)
        self.assertFalse(self.out.exists())
    def test_wrong_derived_digest(self):
        with self.assertRaises(ValueError):
            self.prepare(target_digest="2"*64)
        self.assertFalse(self.out.exists())
    def test_changed_payload(self):
        (self.src / "x64/weaselx64.dll").write_bytes(b"64-bit test")
        with self.assertRaises(ValueError):
            self.prepare()
        self.assertFalse(self.out.exists())
    def test_extra_payload(self):
        (self.src / "x64/debug.pdb").write_bytes(b"debug")
        with self.assertRaises(ValueError):
            self.prepare()
    def test_extra_directory(self):
        (self.src / "extra").mkdir()
        with self.assertRaises(ValueError):
            self.prepare()
    def test_noncanonical_manifest(self):
        raw = self.raw.replace(b"\n", b"\r\n")
        with self.assertRaises(ValueError):
            p.parse(raw, h(raw))
    def test_collision(self):
        addon = dict(self.records[0], target_path="x64/HagemiIMEx64.dll")
        with self.assertRaises(ValueError):
            p.registration_layout(self.records + [addon])
    def test_no_replacement(self):
        self.out.mkdir()
        marker = self.out / "my-file"
        marker.write_bytes(b"keep")
        with self.assertRaises(FileExistsError):
            self.prepare()
        self.assertEqual(marker.read_bytes(), b"keep")
    def test_fixture_cannot_claim_real(self):
        with self.assertRaises(ValueError):
            p.prepare(self.src, self.out, source_digest=h(self.raw), target_digest=h(self.target), real=True)
        self.assertFalse(self.out.exists())
    def test_typed_report_contract(self):
        self.assertEqual(p.validate_report(json.dumps(p.EXPECTED_REPORT)), p.EXPECTED_REPORT)
        for key, value in [("system_registered", "false"), ("asset_count", "85"),
                           ("complete_distribution_verified", True), ("source_manifest_sha256", "a"*64),
                           ("build_only", 1), ("status", "success")]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                p.validate_report(json.dumps(dict(p.EXPECTED_REPORT, **{key: value})))
        missing = dict(p.EXPECTED_REPORT)
        del missing["public_release_allowed"]
        with self.assertRaises(ValueError):
            p.validate_report(json.dumps(missing))
    def test_compiled_member_inventory(self):
        expected = {"generation.manifest", "x64/HagemiIMEx64.dll"}
        def listing(entries):
            return "Path = artifact.exe\nType = Nsis\n----------\n" + "\n\n".join(
                f"Path = {p}\nSize = 10" for p in entries)
        p.validate_archive_listing(listing(sorted(expected)), expected)
        p.validate_archive_listing(listing(["$INSTDIR/" + rel for rel in sorted(expected)]), expected)
        for paths in (["generation.manifest", "generation.manifest"],
                      ["generation.manifest", "Generation.Manifest"],
                      [*expected, "generation.manifest"], ["generation.manifest", "x64/extra.dll"],
                      ["generation.manifest", "../x64/HagemiIMEx64.dll"]):
            with self.subTest(paths=paths), self.assertRaises(ValueError):
                p.validate_archive_listing(listing(paths), expected)
        with self.assertRaises(ValueError):
            p.validate_archive_listing(listing(sorted(expected)).replace("Size = 10", "Folder = +"), expected)
    def test_path_validation(self):
        for path in ("../escape.exe", "x64/$OUTDIR.dll", "x64/a*.dll"):
            with self.assertRaises(ValueError):
                p.render_nsis([dict(self.records[0], target_path=path)])

if __name__ == "__main__":
    unittest.main()
