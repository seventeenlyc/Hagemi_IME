"""Portable contract tests; no native runtime claims."""
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
import run_ab as ab


class ABTests(unittest.TestCase):
    def test_fixed_suites(self):
        cases = [c for name, sha in ab.FIXTURES.items() for c in ab.load_fixed_cases(ab.HERE / name, sha)]
        self.assertEqual(len(cases), 90)
        self.assertEqual(len({c["id"] for c in cases}), 90)
        self.assertEqual(ab.sha(ab.cases_bytes(cases[:45])), ab.FIXTURES["synthetic_cases.tsv"])
        self.assertEqual(ab.sha(ab.cases_bytes(cases[45:])), ab.FIXTURES["holdout.tsv"])

    def test_candidate_inputs(self):
        rows = ab.load_curated(ab.REPO / "data/dicts/curated")
        self.assertEqual(len(rows), 225)
        self.assertEqual(len({w for w, _, _ in rows}), 225)
        pairs = {(w, p.replace(" ", "")) for w, p, _ in rows}
        counts = [sum((c["expected_word"], c["pinyin"]) in pairs for c in ab.load_fixed_cases(ab.HERE / name, sha))
                  for name, sha in ab.FIXTURES.items()]
        self.assertEqual(counts, [10, 4])
        raw, included = ab.create_pack(rows, {rows[0][0]})
        self.assertEqual(len(included), 224)
        self.assertNotIn(rows[0][0], included)
        self.assertIn(b"use_preset_vocabulary: false", raw)
        self.assertNotIn(b"import_tables:", raw)
        with self.assertRaises(ValueError):
            ab.create_pack(rows, {w for w, _, _ in rows})
        with TemporaryDirectory() as d:
            p = Path(d)
            for name in ab.CANDIDATES:
                (p / name).write_bytes((ab.REPO / "data/dicts/curated" / name).read_bytes() + b"x")
            with self.assertRaises(ValueError):
                ab.load_curated(p)

    def test_pack_evidence(self):
        logs = b"CONTROL deploy_success=1 zh_hans_conversion=1\n"
        positive = logs + b"rebuilding pack 'hagemi_modern_experimental'\nloaded pack: hagemi_modern_experimental\n"
        self.assertEqual(ab.log_evidence(positive, True), logs)
        self.assertEqual(ab.log_evidence(positive.replace(b"\n", b"\r\n"), True), logs)
        self.assertEqual(ab.log_evidence(logs, False), logs)
        for bad in (logs, positive.replace(b"loaded pack: hagemi_modern_experimental", b"loaded pack: hagemi_modern_experimental_extra"),
                    positive.replace(b"rebuilding pack 'hagemi_modern_experimental'", b"rebuilding pack 'hagemi_modern_experimental' trailing"),
                    positive + b"failed to build pack: hagemi_modern_experimental",
                    positive + b"dropping entry 'invalid'", positive + b"invalid syllable in dictionary entry"):
            with self.assertRaises(ValueError):
                ab.log_evidence(bad, True)
        with self.assertRaises(ValueError):
            ab.log_evidence(positive, False)

    def test_per_suite_regression_and_miss(self):
        cases = [
            dict(id="cl_01",category="common_legacy",expected_word="甲",pinyin="jia"),
            dict(id="hm_01",category="tech_modern",expected_word="乙",pinyin="yi"),
            dict(id="cu_001",category="curated",expected_word="丙",pinyin="bing"),
            dict(id="cu_002",category="curated",expected_word="丁",pinyin="ding")]
        b = [dict(rank="1",top1="甲"),dict(rank="0",top1="他"),dict(rank="0",top1="他"),dict(rank="1",top1="丁")]
        a = [dict(rank="2",top1="他"),dict(rank="1",top1="乙"),dict(rank="5",top1="他"),dict(rank="0",top1="他")]
        rows, groups, overlaps, reg = ab.compare(cases,b,a,{"乙","丙"},{("乙","yi"),("丙","bing")})
        self.assertEqual(reg,["cl_01"])
        self.assertEqual(overlaps["holdout/exact_pair_overlap"]["improved"],1)
        self.assertEqual(overlaps["original/no_exact_pair_overlap"]["regressed"],1)
        self.assertEqual(groups["holdout/tech_modern"]["improved"],1)
        self.assertEqual(groups["curated/packed"]["pack_top10"],1)
        self.assertEqual(groups["curated/exact_text_skipped"]["regressed"],1)
        self.assertEqual(len(rows),4)
        with self.assertRaises(ValueError):
            ab.compare(cases,b,a[:-1],set(),set())


if __name__ == "__main__":
    unittest.main()
