#!/usr/bin/env python3
"""Offline contract and negative tests for tests/modern_dict_baseline/run_simp_ab.py."""
from __future__ import annotations

from pathlib import Path
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import run_simp_ab as rsa

BASE_LOG = (
    "I20261231 12:00:00.000000 1000 entry_collector.cc:116] loading preset vocabulary: essay-zh-hans\n"
    "I20261231 12:00:01.000000 1000 octagram.cc:29] use grammar: zh-hans-t-essay-bgw\n"
    "I20261231 12:00:01.100000 1000 gram_db.cc:14] loading gram db: C:\\tmp\\shared\\zh-hans-t-essay-bgw.gram\n"
    "I20261231 12:00:01.200000 1000 gram_db.cc:44] found double array image of size 40920000.\n"
    "CONTROL deploy_success=1 native_zh_hans=1 demotions_verified=12\n"
    "METRIC deploy_ms=420 generated_bytes=1234567 schema=hagemi_pinyin_simp cases=2\n"
    "SUMMARY category=common_legacy total=1 top1=1 top10=1\n"
    "SUMMARY category=tech_modern total=1 top1=1 top10=1\n"
)

PACK_LOG = (
    "I20261231 12:00:00.000000 1000 entry_collector.cc:116] loading preset vocabulary: essay-zh-hans\n"
    "I20261231 12:00:00.500000 1000 dict_compiler.cc:90] rebuilding pack 'hagemi_modern_curated'\n"
    "I20261231 12:00:01.000000 1000 dictionary.cc:120] loaded pack: hagemi_modern_curated\n"
    "I20261231 12:00:01.000000 1000 octagram.cc:29] use grammar: zh-hans-t-essay-bgw\n"
    "I20261231 12:00:01.100000 1000 gram_db.cc:14] loading gram db: C:\\tmp\\shared\\zh-hans-t-essay-bgw.gram\n"
    "I20261231 12:00:01.200000 1000 gram_db.cc:44] found double array image of size 40920000.\n"
    "CONTROL deploy_success=1 native_zh_hans=1 demotions_verified=12\n"
    "METRIC deploy_ms=450 generated_bytes=1245678 schema=hagemi_pinyin_simp cases=2\n"
    "SUMMARY category=common_legacy total=1 top1=1 top10=1\n"
    "SUMMARY category=tech_modern total=1 top1=1 top10=1\n"
)

SAMPLE_CASES = [
    {"id": "cl_01", "category": "common_legacy", "pinyin": "zhongguo", "expected_word": "中国"},
    {"id": "tm_01", "category": "tech_modern", "pinyin": "zhinengti", "expected_word": "智能体"},
]
SAMPLE_TSV = (
    "id\tcategory\texpected_word\trank\ttop1\n"
    "cl_01\tcommon_legacy\t中国\t1\t中国\n"
    "tm_01\ttech_modern\t智能体\t1\t智能体\n"
).encode("utf-8")


class TestSimpABContract(unittest.TestCase):
    def test_valid_logs_and_report_parse(self) -> None:
        m_base = rsa.verify_simp_log_evidence(BASE_LOG.encode("utf-8"), packed=False)
        rep_base = rsa.parse_simp_report(SAMPLE_TSV, m_base, SAMPLE_CASES)
        self.assertEqual(rep_base["deploy_ms"], 420)
        self.assertEqual(rep_base["groups"]["common_legacy"]["top1"], 1)

        m_pack = rsa.verify_simp_log_evidence(PACK_LOG.encode("utf-8"), packed=True)
        rep_pack = rsa.parse_simp_report(SAMPLE_TSV, m_pack, SAMPLE_CASES)
        self.assertEqual(rep_pack["deploy_ms"], 450)

    def test_reject_missing_essay_hans_load(self) -> None:
        bad = BASE_LOG.replace("loading preset vocabulary: essay-zh-hans", "loading preset vocabulary: essay")
        with self.assertRaises(ValueError):
            rsa.verify_simp_log_evidence(bad.encode("utf-8"), packed=False)

    def test_reject_missing_or_failed_octagram(self) -> None:
        for snippet in (
            "use grammar: zh-hans-t-essay-bgw",
            "zh-hans-t-essay-bgw.gram",
            "found double array image of size 40920000.",
        ):
            with self.assertRaises(ValueError):
                rsa.verify_simp_log_evidence(BASE_LOG.replace(snippet, "").encode("utf-8"), packed=False)

        with self.assertRaises(ValueError):
            rsa.verify_simp_log_evidence(
                (BASE_LOG + "E123 failed to load grammar database: zh-hans-t-essay-bgw\n").encode("utf-8"),
                packed=False,
            )

    def test_reject_pack_arm_mismatch_and_compile_errors(self) -> None:
        with self.assertRaises(ValueError):
            rsa.verify_simp_log_evidence(PACK_LOG.encode("utf-8"), packed=False)
        with self.assertRaises(ValueError):
            rsa.verify_simp_log_evidence(BASE_LOG.encode("utf-8"), packed=True)
        with self.assertRaises(ValueError):
            rsa.verify_simp_log_evidence(
                PACK_LOG.replace("rebuilding pack 'hagemi_modern_curated'", "").encode("utf-8"),
                packed=True,
            )
        with self.assertRaises(ValueError):
            rsa.verify_simp_log_evidence(
                (PACK_LOG + "W123 dropping entry 'bad'\n").encode("utf-8"),
                packed=True,
            )

    def test_reject_wrong_schema_or_missing_native_control(self) -> None:
        m = rsa.verify_simp_log_evidence(BASE_LOG.encode("utf-8"), packed=False)
        with self.assertRaises(ValueError):
            rsa.parse_simp_report(SAMPLE_TSV, m.replace(b"schema=hagemi_pinyin_simp", b"schema=luna_pinyin"), SAMPLE_CASES)
        with self.assertRaises(ValueError):
            rsa.parse_simp_report(SAMPLE_TSV, m.replace(b"native_zh_hans=1", b"zh_hans_conversion=1"), SAMPLE_CASES)
        with self.assertRaises(ValueError):
            rsa.parse_simp_report(SAMPLE_TSV, m.replace(b"demotions_verified=12", b"demotions_verified=11"), SAMPLE_CASES)


if __name__ == "__main__":
    unittest.main()
