#!/usr/bin/env python3
"""Offline contract & negative tests for smart-correction 4-arm real-librime A/B harness."""
from __future__ import annotations

import math
from pathlib import Path
import sys
import unittest

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(REPO / "scripts"))
sys.path.insert(0, str(HERE))

import prepare_english_dict as ped
import prepare_simplified_base as psb
import run_correction_ab as rca

QWERTY_COORDS: dict[str, tuple[float, float]] = {
    **{c: (float(i), 0.0) for i, c in enumerate("qwertyuiop")},
    **{c: (float(i) + 0.25, 1.0) for i, c in enumerate("asdfghjkl")},
    **{c: (float(i) + 0.75, 2.0) for i, c in enumerate("zxcvbnm")},
}

# Verified intended standard pinyin for every adjacent_key case in typo_cases.tsv
ADJACENT_INTENDED: dict[str, str] = {
    "aj_01": "kaixin",
    "aj_02": "nihao",
    "aj_03": "women",
    "aj_04": "pengyou",
    "aj_05": "shuijiao",
    "aj_06": "jintian",
    "aj_07": "zhege",
    "aj_08": "shijian",
    "aj_09": "xuexiao",
    "aj_10": "dianhua",
    "aj_11": "diannao",
    "aj_12": "gongzuo",
    "aj_13": "beijing",
    "aj_14": "xuexi",
    "aj_15": "zhongguo",
    "aj_16": "shanghai",
    "aj_17": "mingtian",
    "aj_18": "tianqi",
    "aj_19": "xianzai",
    "aj_20": "shiqing",
}


def _make_log(arm: str, *, empty_cg: int = 0) -> str:
    return (
        "I20261231 23:00:00.000000 1000 entry_collector.cc:116] loading preset vocabulary: essay-zh-hans\n"
        "I20261231 23:00:00.500000 1000 dictionary.cc:120] loaded pack: hagemi_modern_curated\n"
        "I20261231 23:00:00.800000 1000 dict_compiler.cc:95] compiling hagemi_english\n"
        "I20261231 23:00:01.000000 1000 octagram.cc:29] use grammar: zh-hans-t-essay-bgw\n"
        "I20261231 23:00:01.100000 1000 gram_db.cc:14] loading gram db: C:\\tmp\\shared\\zh-hans-t-essay-bgw.gram\n"
        "I20261231 23:00:01.200000 1000 gram_db.cc:44] found double array image of size 40920000.\n"
        f"CONTROL deploy_success=1 native_zh_hans=1 arm={arm}\n"
        f"METRIC deploy_ms=420 table_bytes=5000000 prism_bytes=300000 generated_bytes=6000000 "
        f"p50_us=850 p95_us=1900 p99_us=3100 schema=hagemi_pinyin_simp arm={arm} cases=4\n"
        "SUMMARY category=common_legacy total=1 top1=1 top10=1 empty=0\n"
        "SUMMARY category=adjacent_key total=1 top1=1 top10=1 empty=0\n"
        f"SUMMARY category=clean_guard total=1 top1={0 if empty_cg else 1} top10={0 if empty_cg else 1} empty={empty_cg}\n"
        "SUMMARY category=english_guard total=1 top1=1 top10=1 empty=0\n"
    )


SAMPLE_CASES = [
    {"id": "cl_01", "category": "common_legacy", "pinyin": "zhongguo", "expected_word": "中国"},
    {"id": "aj_01", "category": "adjacent_key", "pinyin": "jaixin", "expected_word": "开心"},
    {"id": "cg_09", "category": "clean_guard", "pinyin": "w", "expected_word": "我"},
    {"id": "eg_01", "category": "english_guard", "pinyin": "python", "expected_word": "Python"},
]


def _make_stdout(*, empty_cg: bool = False) -> bytes:
    cg_line = (
        "cg_09\tclean_guard\tw\t我\t0\t<empty>\t<empty>\t500\n"
        if empty_cg
        else "cg_09\tclean_guard\tw\t我\t1\t我\t我|为|无\t600\n"
    )
    return (
        "id\tcategory\tpinyin\texpected_word\trank\ttop1\ttop3\tlatency_us\n"
        "cl_01\tcommon_legacy\tzhongguo\t中国\t1\t中国\t中国|中果|忠国\t900\n"
        "aj_01\tadjacent_key\tjaixin\t开心\t1\t开心\t开心|加心|家新\t1200\n"
        + cg_line
        + "eg_01\tenglish_guard\tpython\tPython\t1\tPython\tPython|拍森\t700\n"
    ).encode("utf-8")


class TestCorrectionABContract(unittest.TestCase):
    def test_typo_cases_suite_integrity_and_qwerty_geometry(self) -> None:
        rows, digest = rca.load_typo_cases()
        self.assertEqual(len(rows), 80)
        self.assertEqual(len(digest), 64)

        by_id = {r["id"]: r for r in rows}
        self.assertEqual(by_id["aj_01"]["pinyin"], "jaixin")
        self.assertEqual(by_id["aj_01"]["expected_word"], "开心")
        self.assertEqual(by_id["fz_01"]["pinyin"], "zenjin")
        self.assertEqual(by_id["fz_01"]["expected_word"], "震惊")

        # Every adjacent_key case must differ by exactly 1 physically adjacent QWERTY key.
        adj_rows = [r for r in rows if r["category"] == "adjacent_key"]
        self.assertEqual({r["id"] for r in adj_rows}, set(ADJACENT_INTENDED))
        for r in adj_rows:
            typed = r["pinyin"]
            intended = ADJACENT_INTENDED[r["id"]]
            self.assertEqual(len(typed), len(intended), f"Length mismatch on {r['id']}")
            diffs = [(a, b) for a, b in zip(typed, intended) if a != b]
            self.assertEqual(len(diffs), 1, f"Expected single-key substitution on {r['id']}: {diffs}")
            c1, c2 = diffs[0]
            x1, y1 = QWERTY_COORDS[c1]
            x2, y2 = QWERTY_COORDS[c2]
            dist = math.hypot(x1 - x2, y1 - y2)
            self.assertLessEqual(dist, 1.35, f"Keys {c1!r} and {c2!r} not QWERTY neighbors on {r['id']} (d={dist:.2f})")

        # Every english_guard case must match curated English TSV display & code verbatim.
        curated_en, _ = ped.load_curated_english(check_pin=True)
        en_map = {code: disp for disp, code, _w, _cat in curated_en}
        for r in rows:
            if r["category"] == "english_guard":
                self.assertIn(r["pinyin"], en_map, f"Missing English guard code: {r['pinyin']}")
                self.assertEqual(r["expected_word"], en_map[r["pinyin"]], f"Case mismatch on {r['id']}")

    def test_valid_log_and_report_parse_including_empty_menu_in_strict(self) -> None:
        m_smart = rca.verify_correction_log_evidence(_make_log("smart").encode("utf-8"), "smart")
        rows_smart, rep_smart = rca.parse_correction_report(_make_stdout(), m_smart, SAMPLE_CASES, "smart")
        self.assertEqual(len(rows_smart), 4)
        self.assertEqual(rep_smart["p99_us"], 3100)
        self.assertEqual(rep_smart["groups"]["adjacent_key"]["top1"], 1)

        m_strict = rca.verify_correction_log_evidence(
            _make_log("smart_fuzzy_strict", empty_cg=1).encode("utf-8"), "smart_fuzzy_strict"
        )
        rows_strict, rep_strict = rca.parse_correction_report(
            _make_stdout(empty_cg=True), m_strict, SAMPLE_CASES, "smart_fuzzy_strict"
        )
        self.assertEqual(rows_strict[2]["top1"], "<empty>")
        self.assertEqual(rep_strict["groups"]["clean_guard"]["empty"], 1)

    def test_reject_tampered_logs_or_metrics(self) -> None:
        base_log = _make_log("smart")
        for snippet in (
            "loading preset vocabulary: essay-zh-hans",
            "loaded pack: hagemi_modern_curated",
            "hagemi_english",
            "use grammar: zh-hans-t-essay-bgw",
            "found double array image of size 40920000.",
        ):
            with self.assertRaises(ValueError):
                rca.verify_correction_log_evidence(base_log.replace(snippet, "").encode("utf-8"), "smart")

        m = rca.verify_correction_log_evidence(base_log.encode("utf-8"), "smart")
        with self.assertRaises(ValueError):
            rca.parse_correction_report(_make_stdout(), m, SAMPLE_CASES, "baseline")

        bad_stdout = _make_stdout().replace(b"1\t\xe5\xbc\x80\xe5\xbf\x83", b"1\t\xe9\x94\x99\xe8\xaf\xaf")
        with self.assertRaises(ValueError):
            rca.parse_correction_report(bad_stdout, m, SAMPLE_CASES, "smart")

        bad_empty = _make_stdout(empty_cg=True).replace(b"0\t<empty>", b"1\t<empty>")
        m_strict = rca.verify_correction_log_evidence(
            _make_log("smart_fuzzy_strict", empty_cg=1).encode("utf-8"), "smart_fuzzy_strict"
        )
        with self.assertRaises(ValueError):
            rca.parse_correction_report(bad_empty, m_strict, SAMPLE_CASES, "smart_fuzzy_strict")

    def test_custom_fuzzy_include_parser_and_summary_markdown(self) -> None:
        out = b"custom_fuzzy_include\tzenjin_rank\tzenjin_top1\tjaixin_rank\tjaixin_top1\n1\t1\t\xe9\x9c\x87\xe6\x83\x8a\t1\t\xe5\xbc\x80\xe5\xbf\x83\n"
        err = b"CONTROL custom_fuzzy_include=1 zenjin_rank=1 jaixin_rank=1\n"
        parsed = rca.parse_custom_fuzzy_check(out, err)
        self.assertTrue(parsed["verified"])
        self.assertEqual(parsed["zenjin_rank"], 1)
        self.assertEqual(parsed["zenjin_top1"], "震惊")

        with self.assertRaises(ValueError):
            rca.parse_custom_fuzzy_check(out, b"CONTROL custom_fuzzy_include=1 zenjin_rank=2 jaixin_rank=1\n")

        # End-to-end build_comparison + render_summary_markdown smoke
        arm_rows = {}
        arm_reports = {}
        for arm in psb.CORRECTION_PROFILES:
            empty_cg = arm == "smart_fuzzy_strict"
            m = rca.verify_correction_log_evidence(
                _make_log(arm, empty_cg=int(empty_cg)).encode("utf-8"), arm
            )
            rows, metrics = rca.parse_correction_report(_make_stdout(empty_cg=empty_cg), m, SAMPLE_CASES, arm)
            # Fill remaining categories with zero-total placeholders only for markdown render smoke
            for cat in rca.ALL_CATEGORY_ORDER:
                metrics["groups"].setdefault(cat, {"total": 0, "top1": 0, "top10": 0, "empty": 0})
            arm_rows[arm] = rows
            arm_reports[arm] = {"metrics": metrics}

        table, deltas = rca.build_comparison(SAMPLE_CASES, arm_rows)
        self.assertEqual(len(table), 4)
        self.assertEqual(len(deltas["smart"]["clean_315_top1_regressions"]), 0)
        self.assertEqual(len(deltas["smart_fuzzy_strict"]["clean_guard_regressions"]), 1)

        md = rca.render_summary_markdown({
            "git_commit": "0" * 40,
            "schema_id": psb.SCHEMA_ID,
            "custom_fuzzy_include": parsed,
            "arms": arm_reports,
            "deltas_vs_baseline": deltas,
            "spotlight_rows": table,
        })
        self.assertIn("Hagemi IME Smart Correction 4-Arm", md)
        self.assertIn("`jaixin`", md)
        self.assertIn("`smart_fuzzy_strict`", md)


if __name__ == "__main__":
    unittest.main()
