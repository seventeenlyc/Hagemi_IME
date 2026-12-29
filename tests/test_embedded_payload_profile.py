"""The two fixed embedded payload profiles cannot be interchanged."""
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import generate_embedded_setup as g

def build_records(extra=()):
    names = ["x64/HagemiIMEx64.dll", "x86/HagemiIME.dll"]
    names += [f"x64/native{i}.exe" for i in range(9)]
    names += [f"x64/data/static{i}.yaml" for i in range(68)]
    names += [f"licenses/license{i}.txt" for i in range(6)]
    names += list(extra)
    return [{"target_path": name, "size_bytes": len(name),
             "sha256": hashlib.sha256(name.encode("ascii")).hexdigest()} for name in names]

class Profiles(unittest.TestCase):
    def test_existing_85_and_exact_89(self):
        g.verified_profile(build_records(), False)
        g.verified_profile(build_records(g.FIRST_RUN_MODULES), True)
        for rows, mode in [(build_records(), True), (build_records(g.FIRST_RUN_MODULES), False)]:
            with self.assertRaises(ValueError):
                g.verified_profile(rows, mode)
    def test_wrong_module_and_renames(self):
        for names in [set(g.FIRST_RUN_MODULES) - {"x64/first_run/ensure_user_tip.ps1"} | {"x64/first_run/unknown.ps1"},
                      set(g.FIRST_RUN_MODULES) | {"x64/first_run/extra.ps1"}]:
            with self.assertRaises(ValueError):
                g.verified_profile(build_records(names), True)
        rows=build_records(g.FIRST_RUN_MODULES)
        rows[0]["target_path"]="x64/weaselx64.dll"
        with self.assertRaises(ValueError):
            g.verified_profile(rows, True)
    def test_emit_requires_independent_digest(self):
        with tempfile.TemporaryDirectory() as td:
            source=Path(td)/"source"
            source.mkdir()
            records=build_records(g.FIRST_RUN_MODULES)
            for row in records:
                path=source/row["target_path"]
                path.parent.mkdir(parents=True,exist_ok=True)
                path.write_bytes(row["target_path"].encode("ascii"))
            raw=g.payload.serialize(records)
            (source/"generation.manifest").write_bytes(raw)
            out=Path(td)/"out"
            with self.assertRaises(ValueError):
                g.emit(source,out,first_run=True)
            self.assertFalse(out.exists())
            with patch.object(g,"FIRST_RUN_MANIFEST",g.payload.digest(raw)):
                g.emit(source,out,first_run=True)
                self.assertIn("std::array<Entry,89>",(out/"payload_resources.hpp").read_text())
                self.assertEqual(len((out/"payload.rc").read_text().splitlines()),90)
            with self.assertRaises(FileExistsError), patch.object(g,"FIRST_RUN_MANIFEST",g.payload.digest(raw)):
                g.emit(source,out,first_run=True)
    def test_hosted_launcher_profile(self):
        g.verified_profile(build_records(g.LAUNCHER_EXTRAS), False, launcher_candidate=True)
        for rows in (build_records(g.FIRST_RUN_MODULES),
                     build_records(g.LAUNCHER_EXTRAS-{"x64/HagemiIME-FirstRun.exe"}|{"x64/wrong.exe"})):
            with self.assertRaises(ValueError):
                g.verified_profile(rows, False, launcher_candidate=True)
        with tempfile.TemporaryDirectory() as td:
            root=Path(td)/"source";root.mkdir()
            rows=build_records(g.LAUNCHER_EXTRAS)
            for row in rows:
                p=root/row["target_path"];p.parent.mkdir(parents=True,exist_ok=True)
                p.write_bytes(row["target_path"].encode("ascii"))
            raw=g.payload.serialize(rows);(root/"generation.manifest").write_bytes(raw)
            out=Path(td)/"out"
            with self.assertRaises(ValueError):
                g.emit(root,out,launcher_manifest="0"*64)
            self.assertFalse(out.exists())
            g.emit(root,out,launcher_manifest=g.payload.digest(raw))
            header=(out/"payload_resources.hpp").read_text()
            self.assertIn("std::array<Entry,91>",header)
            self.assertIn("hosted_launcher_candidate=true",header)
            self.assertIn("owner_launcher_candidate=false",header)
            self.assertEqual(len((out/"payload.rc").read_text().splitlines()),92)

    def test_owner_launcher_profile_is_distinct_and_exact(self):
        with tempfile.TemporaryDirectory() as td:
            root=Path(td)/"source";root.mkdir()
            rows=build_records(g.LAUNCHER_EXTRAS)
            for row in rows:
                p=root/row["target_path"];p.parent.mkdir(parents=True,exist_ok=True)
                p.write_bytes(row["target_path"].encode("ascii"))
            raw=g.payload.serialize(rows);(root/"generation.manifest").write_bytes(raw)
            digest=g.payload.digest(raw)
            out=Path(td)/"owner"
            for options in (dict(owner_launcher_manifest="0"*64),
                            dict(owner_launcher_manifest=g.FIRST_RUN_MANIFEST),
                            dict(owner_launcher_manifest=digest,launcher_manifest=digest),
                            dict(owner_launcher_manifest=digest,first_run=True)):
                with self.assertRaises(ValueError):
                    g.emit(root,out,**options)
                self.assertFalse(out.exists())
            g.emit(root,out,owner_launcher_manifest=digest)
            header=(out/"payload_resources.hpp").read_text()
            self.assertIn("std::array<Entry,91>",header)
            self.assertIn("hosted_launcher_candidate=false",header)
            self.assertIn("owner_launcher_candidate=true",header)
            self.assertEqual(len((out/"payload.rc").read_text().splitlines()),92)

    def test_fixed_manifest_modes_are_distinct(self):
        self.assertNotEqual(g.FIRST_RUN_MANIFEST,g.payload.REGISTERED_MANIFEST)
        self.assertEqual(g.FIRST_RUN_MANIFEST,"0a164bde73159f73f14b14b343135afeef69c85235a8947190c6c95931abbbad")

if __name__=="__main__":
    unittest.main()
