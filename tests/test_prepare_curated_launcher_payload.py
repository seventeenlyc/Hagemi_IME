import copy
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import generate_embedded_setup as embedded
from prepare_curated_launcher_payload import (ORIGINAL_SCHEMA, NEW_SCHEMA, NEW_PACK, SCHEMA, PACK,
                                              plan, projection_from_bytes, row, stage)


def fixture():
    r = [row("x64/HagemiIMEx64.dll", 1, "a"*64), row("x86/HagemiIME.dll", 1, "a"*64)]
    r += [row(f"x64/runtime{i}.exe", 1, "a"*64) for i in range(9)]
    r += [row(f"licenses/license{i}.txt", 1, "b"*64) for i in range(6)]
    r += [row(SCHEMA, *ORIGINAL_SCHEMA)]
    r += [row(f"x64/data/file{i}.yaml", 1, "c"*64) for i in range(67)]
    r += [row(p, 1, "d"*64) for p in sorted(embedded.LAUNCHER_EXTRAS)]
    projection = {"assets": [
        dict(source=x["target_path"][4:], size=x["size_bytes"], sha256=x["sha256"])
        for x in r if x["target_path"].startswith("x64/data/") and x["target_path"] != SCHEMA
    ] + [
        dict(source=SCHEMA[4:], size=NEW_SCHEMA[0], sha256=NEW_SCHEMA[1]),
        dict(source=PACK[4:], size=NEW_PACK[0], sha256=NEW_PACK[1])
    ]}
    return r, projection


class CuratedLauncherTests(unittest.TestCase):
    def test_exact_delta(self):
        old, projection = fixture()
        out = plan(old, projection)
        self.assertEqual((len(old), len(out)), (91, 92))
        a = {r["target_path"]: r for r in old}
        b = {r["target_path"]: r for r in out}
        self.assertEqual(set(b) - set(a), {PACK})
        self.assertEqual({k for k in a if a[k] != b[k]}, {SCHEMA})
        # The old profile still rejects the new payload explicitly.
        with self.assertRaises(ValueError):
            embedded.verified_profile(out, False, launcher_candidate=True)

    def test_reject_bad_shapes(self):
        old, projection = fixture()
        for p in (
            {"assets": projection["assets"][:-1]},
            {"assets": projection["assets"] + projection["assets"][:1]},
            {"assets": [{**projection["assets"][0], "sha256": "e"*64}] + projection["assets"][1:]},
            {"assets": projection["assets"][:-1] + [dict(source="data/evil.yaml",size=NEW_PACK[0],sha256=NEW_PACK[1])]},
        ):
            with self.assertRaises(ValueError):
                plan(old, p)
        wrong = copy.deepcopy(old)
        next(r for r in wrong if r["target_path"] == SCHEMA)["sha256"] = "f"*64
        with self.assertRaises(ValueError):
            plan(wrong, projection)

    def test_scope_and_projection_lock(self):
        with self.assertRaisesRegex(ValueError, "Reviewed projection digest mismatch"):
            projection_from_bytes(b"{}")
        with patch.dict("os.environ", {}, clear=True):
            with self.assertRaisesRegex(ValueError, "Exact hosted candidate branch required"):
                stage()


if __name__ == "__main__":
    unittest.main()
