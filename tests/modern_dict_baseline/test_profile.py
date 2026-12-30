import unittest
import contextlib
import io
import json
import os
import tempfile
import time
from pathlib import Path
from run_profile import enable_schema, parse_phase, require_stale_pack, write_schema_revision, print_report, PACK


class ProfileContracts(unittest.TestCase):
    def test_schema_exact(self):
        raw = b"schema: x\ntranslator:\n  dictionary: luna_pinyin\n"
        enabled = enable_schema(raw)
        self.assertEqual(enabled.replace(b"  packs: [" + PACK.encode() + b"]\n", b""), raw)
        for value in (b"translator:\n", raw + b"translator:\n", raw + b"  packs: []\n"):
            with self.assertRaises(ValueError):
                enable_schema(value)

    def test_training_and_identity(self):
        good = "PROFILE\t时节\t2\t30\t1\t0\t1\n".encode()
        self.assertEqual(parse_phase(good, b"PROFILE_SCHEMA_PACKS=0\n", "train")["commits"], 30)
        for bad in (good.replace(b"\t30\t", b"\t0\t"), good.replace(b"\t2\t", b"\t1\t"),
                    good.replace(b"\t30\t1", b"\t30\t2")):
            with self.assertRaises(ValueError):
                parse_phase(bad, b"PROFILE_SCHEMA_PACKS=0\n", "train")
        with self.assertRaises(ValueError):
            parse_phase(good, b"", "base")

    def test_schema_revision(self):
        with tempfile.TemporaryDirectory() as directory:
            source, compiled = Path(directory) / "source", Path(directory) / "compiled"
            source.write_bytes(b"before")
            compiled.write_bytes(b"compiled")
            past = int(time.time()) - 3
            os.utime(source, (past, past))
            os.utime(compiled, (past, past))
            write_schema_revision(source, compiled, b"after")
            self.assertEqual(source.read_bytes(), b"after")
            self.assertGreater(int(source.stat().st_mtime), past)
            self.assertEqual(compiled.read_bytes(), b"compiled")

    def test_cp1252_report_output(self):
        report = {"target": "时节", "modern": "智能体", "rank": 1}
        raw = io.BytesIO()
        with io.TextIOWrapper(raw, encoding="cp1252", errors="strict") as output:
            with contextlib.redirect_stdout(output):
                print_report(report)
            output.flush()
            encoded = raw.getvalue()
            self.assertTrue(encoded.isascii())
            self.assertEqual(json.loads(encoded.decode("ascii")), report)

    def test_stale_table(self):
        expected = (1024, "a" * 64)
        require_stale_pack(expected, expected)
        for changed in (None, (0, "a" * 64), (1024, "b" * 64)):
            with self.assertRaises(ValueError):
                require_stale_pack(expected, changed)

    def test_pack_log(self):
        good = "PROFILE\t时节\t0\t0\t1\t1\t1\n".encode()
        logs = ("PROFILE_SCHEMA_PACKS=1\nI rebuilding pack '" + PACK + "'\nI loaded pack: " + PACK + "\n").encode()
        self.assertTrue(parse_phase(good, logs, "pack", "时节")["pack_loaded"])
        for bad in (b"", logs.replace(PACK.encode(), (PACK + "_old").encode()), logs + b"invalid syllable in dictionary entry\n"):
            with self.assertRaises(ValueError):
                parse_phase(good, bad, "pack", "时节")
        with self.assertRaises(ValueError):
            parse_phase(good, logs, "rollback", "时节")
        with self.assertRaises(ValueError):
            parse_phase(good, logs.replace(b"PROFILE_SCHEMA_PACKS=1", b"PROFILE_SCHEMA_PACKS=0"), "pack", "时节")
        with self.assertRaises(ValueError):
            parse_phase(good, b"", "base", "视界")


if __name__ == "__main__":
    unittest.main()
