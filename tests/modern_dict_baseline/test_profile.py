import unittest
from run_profile import enable_schema, parse_phase, PACK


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
        self.assertEqual(parse_phase(good, b"", "train")["commits"], 30)
        for bad in (good.replace(b"\t30\t", b"\t0\t"), good.replace(b"\t2\t", b"\t1\t"),
                    good.replace(b"\t30\t1", b"\t30\t2")):
            with self.assertRaises(ValueError):
                parse_phase(bad, b"", "train")
        with self.assertRaises(ValueError):
            parse_phase(good, b"", "base")

    def test_pack_log(self):
        good = "PROFILE\t时节\t0\t0\t1\t1\t1\n".encode()
        logs = ("I rebuilding pack '" + PACK + "'\nI loaded pack: " + PACK + "\n").encode()
        self.assertTrue(parse_phase(good, logs, "pack", "时节")["pack_loaded"])
        for bad in (b"", logs.replace(PACK.encode(), (PACK + "_old").encode()), logs + b"invalid syllable in dictionary entry\n"):
            with self.assertRaises(ValueError):
                parse_phase(good, bad, "pack", "时节")
        with self.assertRaises(ValueError):
            parse_phase(good, logs, "rollback", "时节")
        with self.assertRaises(ValueError):
            parse_phase(good, b"", "base", "视界")


if __name__ == "__main__":
    unittest.main()
