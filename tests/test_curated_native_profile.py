"""Exact curated profile and deliberate launcher replacement, no Windows effects."""
import copy
import hashlib
from pathlib import Path
import sys
import unittest
import tempfile
from unittest.mock import patch
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import generate_embedded_setup as g
import stage_curated_native_payload as n
from test_embedded_payload_profile import build_records

def records():
    rows = build_records(g.LAUNCHER_EXTRAS)
    schema = next(r for r in rows if r["target_path"] == "x64/data/static0.yaml")
    schema.update(target_path=g.CURATED_SCHEMA, size_bytes=g.CURATED_PINS[g.CURATED_SCHEMA][0],
                  sha256=g.CURATED_PINS[g.CURATED_SCHEMA][1])
    rows.append(dict(target_path=g.CURATED_PACK, size_bytes=g.CURATED_PINS[g.CURATED_PACK][0],
                     sha256=g.CURATED_PINS[g.CURATED_PACK][1]))
    return rows

class CuratedNative(unittest.TestCase):
    def test_exact_and_isolated(self):
        rows = records()
        g.verified_curated_profile(rows)
        with self.assertRaises(ValueError):
            g.verified_profile(rows, False, launcher_candidate=True)
        for key in g.CURATED_PINS:
            for field, value in (("size_bytes", 1), ("sha256", "0" * 64)):
                bad = copy.deepcopy(rows)
                next(r for r in bad if r["target_path"] == key)[field] = value
                with self.assertRaises(ValueError):
                    g.verified_curated_profile(bad)
        with self.assertRaises(ValueError):
            g.verified_curated_profile([r for r in rows if r["target_path"] != g.CURATED_PACK])
        with self.assertRaises(ValueError):
            g.verified_curated_profile(rows + [copy.deepcopy(rows[-1])])

    def test_emit_distinct_header_and_refuses_legacy(self):
        with tempfile.TemporaryDirectory() as td:
            source=Path(td)/"source"
            source.mkdir()
            rows=records()
            for r in rows:
                p=source/r["target_path"]
                p.parent.mkdir(parents=True,exist_ok=True)
                raw=r["target_path"].encode("ascii")
                p.write_bytes(raw)
                r.update(size_bytes=len(raw),sha256=g.payload.digest(raw))
            data={r["target_path"]:(r["size_bytes"],r["sha256"]) for r in rows}
            raw=g.payload.serialize(rows)
            (source/"generation.manifest").write_bytes(raw)
            digest=g.payload.digest(raw)
            dest=Path(td)/"out"
            with patch.object(g,"CURATED_PINS",{k:data[k] for k in g.CURATED_PINS}):
                for opts in (dict(launcher_manifest=digest),dict(owner_launcher_manifest=digest),
                             dict(curated_manifest="0"*64),dict(curated_manifest=digest,first_run=True),
                             dict(curated_manifest=digest,owner_launcher_manifest=digest),
                             dict(curated_owner_manifest=digest,curated_manifest=digest),
                             dict(curated_owner_manifest=digest,owner_launcher_manifest=digest),
                             dict(curated_owner_manifest=digest,launcher_manifest=digest),
                             dict(curated_owner_manifest=digest,first_run=True),
                             dict(curated_owner_manifest='0'*64)):
                    with self.assertRaises(ValueError):
                        g.emit(source,dest,**opts)
                    self.assertFalse(dest.exists())
                g.emit(source,dest,curated_manifest=digest)
                owner=Path(td)/'owner'
                g.emit(source,owner,curated_owner_manifest=digest)
                owner_header=(owner/'payload_resources.hpp').read_text()
                self.assertIn('curated_owner_candidate=true',owner_header)
                self.assertNotIn('curated_hosted_candidate',owner_header)
                self.assertIn('owner_launcher_candidate=false',owner_header)
                self.assertIn('std::array<Entry,92>',owner_header)
                self.assertEqual(len((owner/'payload.rc').read_text().splitlines()),93)
            header=(dest/"payload_resources.hpp").read_text()
            self.assertIn("curated_hosted_candidate=true",header)
            self.assertNotIn("curated_owner_candidate",header)
            self.assertIn("hosted_launcher_candidate=false",header)
            self.assertIn("owner_launcher_candidate=false",header)
            self.assertIn("std::array<Entry,92>",header)
            self.assertEqual(len((dest/"payload.rc").read_text().splitlines()),93)

    def test_single_replacement(self):
        rows = records()
        old = copy.deepcopy(rows)
        image = dict(size_bytes=777, sha256=hashlib.sha256(b"curated variant").hexdigest())
        result = n.replace_launcher(rows, image)
        self.assertEqual(rows, old)
        self.assertEqual(len(result), 92)
        changes = [(a, b) for a, b in zip(old, result) if a != b]
        self.assertEqual(len(changes), 1)
        self.assertEqual(changes[0][0]["target_path"], n.LAUNCHER)
        self.assertEqual(changes[0][1]["sha256"], image["sha256"])
        with self.assertRaises(ValueError):
            n.replace_launcher(rows, next(r for r in rows if r["target_path"] == n.LAUNCHER))

if __name__ == "__main__":
    unittest.main()
