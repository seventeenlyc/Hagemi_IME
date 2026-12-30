import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from project_modern_dictionary import (CURATED, PACK, build_pack, parse_curated, project_schema, sha, stage)


class ProjectionTests(unittest.TestCase):
    def test_fixed_curated_inputs(self):
        rows = []
        for name, (digest, count) in CURATED.items():
            raw = (ROOT / "data/dicts/curated" / name).read_bytes()
            rows.extend(parse_curated(raw, count, digest))
            with self.assertRaises(ValueError):
                parse_curated(raw + b"\n", count, digest)
        self.assertEqual(len(rows), 225)
        self.assertEqual(len({w for w, _, _ in rows}), 225)
        with self.assertRaisesRegex(ValueError, "counted differently"):
            build_pack(rows, set())
        # 211 arbitrary surviving rows cannot satisfy the historical byte pin.
        with self.assertRaisesRegex(ValueError, "Historical A/B pack bytes differ"):
            build_pack(rows, {w for w, _, _ in rows[:14]})

    def test_schema_exact_reversible(self):
        raw = b"---\nschema:\n  schema_id: luna_pinyin\ntranslator:\n  dictionary: luna_pinyin\n..."
        for baseline in (raw, raw.replace(b"\n", b"\r\n")):
            new = project_schema(baseline)
            newline = b"\r\n" if b"\r\n" in baseline else b"\n"
            self.assertEqual(new.replace(b"  packs: [" + PACK.encode() + b"]" + newline, b""), baseline)
            self.assertNotEqual(sha(new), sha(baseline))
        for bad in (raw.replace(b"translator:", b"other:"), raw.replace(b"translator:", b"translator:\n  packs: [other]"),
                    raw + b"\r\n", raw + b"\ntranslator:\n"):
            with self.assertRaises(ValueError):
                project_schema(bad)

    def test_unhosted_refusal(self):
        from unittest.mock import patch
        with patch.dict("os.environ", {}, clear=True):
            with self.assertRaisesRegex(ValueError, "Hosted candidate only"):
                stage(ROOT, ROOT, {})


if __name__ == "__main__":
    unittest.main()
