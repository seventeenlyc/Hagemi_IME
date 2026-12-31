#!/usr/bin/env python3
"""Offline contract tests for scripts/prepare_simplified_base.py (normal and -O safe)."""
from __future__ import annotations

import copy
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

import prepare_simplified_base as psb


def _make_synthetic_upstream(directory: Path, fixture_default: bytes) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "pinyin_simp.dict.yaml").write_text(
        "# synthetic\n---\nname: pinyin_simp\nversion: '0.1'\nsort: by_weight\n...\n"
        "中\tzhong\t1000\n国\tguo\t1000\n中国\tzhong guo\t5000\n人工智能\tren gong zhi neng\t100\n",
        encoding="utf-8",
        newline="\n",
    )
    (directory / "pinyin_simp.schema.yaml").write_text(
        "schema:\n  schema_id: pinyin_simp\n", encoding="utf-8", newline="\n"
    )
    (directory / "essay-zh-hans.txt").write_text(
        "中国\t10000\n云计算\t500\n", encoding="utf-8", newline="\n"
    )
    (directory / "grammar.yaml").write_text(
        "hans:\n"
        "  grammar:\n"
        "    language: zh-hans-t-essay-bgw\n"
        "  translator/contextual_suggestions: true\n"
        "  translator/max_homophones: 7\n"
        "  translator/max_homographs: 7\n",
        encoding="utf-8",
        newline="\n",
    )
    (directory / "zh-hans-t-essay-bgw.gram").write_bytes(b"SYNTHETIC_GRAM_BYTES")
    (directory / "default.yaml").write_bytes(fixture_default)
    for name in ("key_bindings.yaml", "punctuation.yaml", "symbols.yaml", "stroke.dict.yaml", "stroke.schema.yaml"):
        (directory / name).write_text(f"# synthetic {name}\n", encoding="utf-8", newline="\n")


class TestPrepareSimplifiedBase(unittest.TestCase):
    def test_repo_lock_and_licenses_pass(self) -> None:
        report = psb.verify_lock_and_licenses(ROOT)
        self.assertEqual(report["scope"], "simplified_base_candidate_only")
        self.assertIs(report["production_release_ready"], False)
        self.assertIs(report["complete_corresponding_source_verified"], False)
        self.assertEqual(report["max_member_bytes"], 64 * 1024 * 1024)
        self.assertEqual(report["recipe_count"], 6)
        self.assertEqual(report["upstream_file_count"], 11)
        spdx_set = {item["spdx"] for item in report["verified_licenses"]}
        self.assertEqual(spdx_set, {"Apache-2.0", "LGPL-3.0-only"})

    def test_reject_duplicate_json_keys(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "dup.json"
            p.write_text('{"a": 1, "a": 2}\n', encoding="utf-8")
            with self.assertRaises(ValueError):
                psb.load_json_strict(p)

    def test_reject_unapproved_repo_and_floating_commit(self) -> None:
        lock = psb.load_json_strict(psb.LOCK_PATH)

        bad_repo = copy.deepcopy(lock)
        bad_repo["upstream_recipes"][0]["repo"] = "iDvel/rime-ice"
        with self.assertRaises(ValueError):
            psb.validate_lock_schema(bad_repo)

        bad_commit = copy.deepcopy(lock)
        bad_commit["upstream_recipes"][0]["commit"] = "main"
        with self.assertRaises(ValueError):
            psb.validate_lock_schema(bad_commit)

        oversized = copy.deepcopy(lock)
        oversized["upstream_recipes"][3]["files"][0]["size"] = psb.MAX_MEMBER_BYTES + 1
        with self.assertRaises(ValueError):
            psb.validate_lock_schema(oversized)

        bad_prod_flag = copy.deepcopy(lock)
        bad_prod_flag["production_release_ready"] = True
        with self.assertRaises(ValueError):
            psb.validate_lock_schema(bad_prod_flag)

    def test_reject_tampered_license_text(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            (repo / "installer" / "licenses").mkdir(parents=True)
            shutil.copyfile(ROOT / "native-dependencies.lock.json", repo / "native-dependencies.lock.json")
            shutil.copyfile(ROOT / "installer" / "simplified_base.lock.json", repo / "installer" / "simplified_base.lock.json")
            shutil.copyfile(ROOT / "installer" / "licenses" / "RIME_RECIPE_LGPL-3.0.txt",
                            repo / "installer" / "licenses" / "RIME_RECIPE_LGPL-3.0.txt")
            (repo / "installer" / "licenses" / "RIME_PINYIN_SIMP_APACHE-2.0.txt").write_bytes(b"tampered\n")
            with self.assertRaises(ValueError):
                psb.verify_lock_and_licenses(repo)

    def test_reject_shared_support_commit_drift(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            (repo / "installer" / "licenses").mkdir(parents=True)
            shutil.copyfile(ROOT / "installer" / "simplified_base.lock.json", repo / "installer" / "simplified_base.lock.json")
            shutil.copyfile(ROOT / "installer" / "licenses" / "RIME_RECIPE_LGPL-3.0.txt",
                            repo / "installer" / "licenses" / "RIME_RECIPE_LGPL-3.0.txt")
            shutil.copyfile(ROOT / "installer" / "licenses" / "RIME_PINYIN_SIMP_APACHE-2.0.txt",
                            repo / "installer" / "licenses" / "RIME_PINYIN_SIMP_APACHE-2.0.txt")
            native = psb.load_json_strict(ROOT / "native-dependencies.lock.json")
            for rec in native["rime_recipes"]:
                if rec["repo"] == "rime/rime-prelude":
                    rec["commit"] = "0" * 40
            (repo / "native-dependencies.lock.json").write_text(json.dumps(native), encoding="utf-8")
            with self.assertRaises(ValueError):
                psb.verify_lock_and_licenses(repo)

    def test_stage_simplified_candidate_synthetic_and_determinism(self) -> None:
        lock = psb.load_json_strict(psb.LOCK_PATH)
        fixture_default = (ROOT / "tests" / "fixtures" / "rime-prelude-f841557-default.yaml").read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            upstream = root / "upstream"
            _make_synthetic_upstream(upstream, fixture_default)

            out_base = root / "out_base"
            rep_base = psb.stage_simplified_candidate(
                upstream,
                ROOT / "data" / "dicts" / "curated",
                out_base,
                lock,
                include_pack_in_schema=False,
                write_pack_file=True,
                verify_upstream_pins=False,
            )
            self.assertEqual(rep_base["file_count"], 14)
            self.assertEqual(rep_base["curated_total"], 225)
            # "人工智能" is in synthetic pinyin_simp and "云计算" is in synthetic essay-zh-hans -> both skipped.
            self.assertEqual(rep_base["curated_exact_text_skipped"], 2)
            self.assertEqual(rep_base["curated_included"], 223)
            self.assertIn("人工智能", rep_base["skipped_words"])
            self.assertIn("云计算", rep_base["skipped_words"])

            schema_text = (out_base / "hagemi_pinyin_simp.schema.yaml").read_text(encoding="utf-8")
            self.assertIn("language: zh-hans-t-essay-bgw", schema_text)
            self.assertIn("dictionary: hagemi_pinyin_simp", schema_text)
            self.assertIn("contextual_suggestions: true", schema_text)
            self.assertNotIn("packs:", schema_text)
            self.assertNotIn("import_preset: symbols", schema_text)
            self.assertIn("'<': { commit: '《' }", schema_text)
            self.assertIn("'>': { commit: '》' }", schema_text)
            self.assertIn("'/': { commit: '／' }", schema_text)
            self.assertIn("'/': { commit: '/' }", schema_text)
            self.assertIn("'[': { commit: '【' }", schema_text)
            self.assertIn("']': { commit: '】' }", schema_text)
            # Zero multi-candidate symbol list popups in either full_shape or half_shape.
            punct_block = schema_text.split("punctuator:\n", 1)[1].split("\nkey_binder:\n", 1)[0]
            for pline in punct_block.splitlines():
                stripped = pline.strip()
                if ":" in stripped and stripped not in ("full_shape:", "half_shape:"):
                    self.assertTrue(
                        "{ commit:" in stripped or "{ pair:" in stripped,
                        f"Punctuator line must direct-commit or pair without popup list: {pline}",
                    )

            dict_text = (out_base / "hagemi_pinyin_simp.dict.yaml").read_text(encoding="utf-8")
            self.assertIn("vocabulary: essay-zh-hans", dict_text)
            self.assertIn("- pinyin_simp", dict_text)
            self.assertIn("崇左\tchong zuo\t30", dict_text)
            self.assertIn("十章\tshi zhang\t5", dict_text)
            self.assertEqual(rep_base["demotion_count"], 129)

            default_text = (out_base / "default.yaml").read_text(encoding="utf-8")
            self.assertIn("- schema: hagemi_pinyin_simp", default_text)
            self.assertNotIn("luna_pinyin", default_text)
            self.assertIn("page_size: 9", default_text)
            self.assertIn("key_binder:", default_text)
            self.assertIn("key_bindings:/windows_compatible_mode_switch", default_text)
            self.assertIn("{ when: has_menu, accept: bracketleft, send: Page_Up }", default_text)
            self.assertIn("{ when: has_menu, accept: bracketright, send: Page_Down }", default_text)

            # Upstream gram file copied byte-for-byte unchanged.
            self.assertEqual((out_base / "zh-hans-t-essay-bgw.gram").read_bytes(), b"SYNTHETIC_GRAM_BYTES")

            # Pack-enabled + English-enabled schema arm matches deterministically and refuses existing output dir.
            out_pack = root / "out_pack"
            rep_pack = psb.stage_simplified_candidate(
                upstream,
                ROOT / "data" / "dicts" / "curated",
                out_pack,
                lock,
                include_pack_in_schema=True,
                include_english=True,
                write_pack_file=True,
                verify_upstream_pins=False,
            )
            pack_schema = (out_pack / "hagemi_pinyin_simp.schema.yaml").read_text(encoding="utf-8")
            self.assertIn("packs: [hagemi_modern_curated]", pack_schema)
            self.assertIn("- hagemi_english", pack_schema)
            self.assertIn("- table_translator@english", pack_schema)
            self.assertIn("initial_quality: 0.5", pack_schema)
            self.assertIn("enable_completion: false", pack_schema)
            self.assertNotIn("table_translator@english", schema_text)
            self.assertEqual(rep_base["pack_sha256"], rep_pack["pack_sha256"])

            with self.assertRaises(ValueError):
                psb.stage_simplified_candidate(
                    upstream,
                    ROOT / "data" / "dicts" / "curated",
                    out_pack,
                    lock,
                    verify_upstream_pins=False,
                )

    def test_reject_invalid_grammar_yaml(self) -> None:
        lock = psb.load_json_strict(psb.LOCK_PATH)
        with self.assertRaises(ValueError):
            psb.verify_grammar_yaml(b"hans:\n  grammar:\n    language: wrong-model\n", lock["grammar_model"])

    def test_demotions_validation_and_negative_guards(self) -> None:
        demotions, digest = psb.load_weight_demotions(ROOT / "data" / "dicts" / "curated")
        self.assertEqual(len(demotions), 129)
        self.assertEqual(digest, psb.DEMOTIONS_PIN[0])

        # Valid override: absent from pinyin_simp, present in essay-zh-hans with higher weight.
        psb.validate_demotions_against_upstream(
            [("崇左", "chong zuo", 30, "geo_archaic")],
            {"中国", "重做"},
            {"崇左": 677},
        )
        # Reject word already in pinyin_simp.
        with self.assertRaises(ValueError):
            psb.validate_demotions_against_upstream(
                [("重做", "chong zuo", 30, "geo_archaic")],
                {"中国", "重做"},
                {"重做": 165},
            )
        # Reject word missing from essay-zh-hans.
        with self.assertRaises(ValueError):
            psb.validate_demotions_against_upstream(
                [("崇左", "chong zuo", 30, "geo_archaic")],
                {"中国"},
                {"其他": 500},
            )
        # Reject non-demoting weight (>= essay weight).
        with self.assertRaises(ValueError):
            psb.validate_demotions_against_upstream(
                [("崇左", "chong zuo", 677, "geo_archaic")],
                {"中国"},
                {"崇左": 677},
            )

    def test_smart_algebra_zero_collision_proof(self) -> None:
        proof = psb.verify_smart_algebra_zero_collision()
        self.assertEqual(proof["rule_count"], len(psb.SMART_SAFE_ALGEBRA_RULES))
        self.assertGreater(proof["total_derived_variants"], 0)
        self.assertEqual(len(proof["generated_by_rule"]), len(psb.SMART_SAFE_ALGEBRA_RULES))

    def test_correction_profiles_and_fuzzy_preset_generation(self) -> None:
        lock = psb.load_json_strict(psb.LOCK_PATH)
        fixture_default = (ROOT / "tests" / "fixtures" / "rime-prelude-f841557-default.yaml").read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            upstream = root / "upstream"
            _make_synthetic_upstream(upstream, fixture_default)

            # 1. baseline keeps exact legacy 14 files, no enable_correction, no fuzzy preset
            out_base = root / "base"
            rep_base = psb.stage_simplified_candidate(
                upstream, ROOT / "data" / "dicts" / "curated", out_base, lock,
                verify_upstream_pins=False, correction_profile="baseline",
            )
            self.assertEqual(rep_base["file_count"], 14)
            self.assertIs(rep_base["fuzzy_preset_written"], False)
            self.assertFalse((out_base / psb.FUZZY_PRESET_FILENAME).exists())
            base_schema = (out_base / "hagemi_pinyin_simp.schema.yaml").read_text(encoding="utf-8")
            self.assertNotIn("enable_correction:", base_schema)
            self.assertNotIn("strict_spelling:", base_schema)
            self.assertNotIn("fuzz/", base_schema)

            # 2. smart enables enable_correction + zero-collision transpositions + emits hagemi_fuzzy_pinyin.yaml
            out_smart = root / "smart"
            rep_smart = psb.stage_simplified_candidate(
                upstream, ROOT / "data" / "dicts" / "curated", out_smart, lock,
                include_pack_in_schema=True, include_english=True,
                verify_upstream_pins=False, correction_profile="smart",
            )
            self.assertEqual(rep_smart["file_count"], 15)
            self.assertEqual(rep_smart["correction_profile"], "smart")
            self.assertIs(rep_smart["fuzzy_preset_written"], True)
            self.assertIsNotNone(rep_smart["fuzzy_preset_sha256"])
            smart_schema = (out_smart / "hagemi_pinyin_simp.schema.yaml").read_text(encoding="utf-8")
            self.assertIn("enable_correction: true", smart_schema)
            self.assertNotIn("strict_spelling:", smart_schema)
            for rule in psb.SMART_SAFE_ALGEBRA_RULES:
                self.assertIn(f"- {rule}", smart_schema)
            self.assertNotIn("fuzz/^([zcs])h([aeiou])/$1$2/", smart_schema)

            fuzzy_yaml = (out_smart / psb.FUZZY_PRESET_FILENAME).read_text(encoding="utf-8")
            for token in (
                "common_fuzzy:",
                "dialect_fuzzy:",
                "patch_common_fuzzy:",
                "patch_common_fuzzy_strict:",
                "patch_dialect_fuzzy:",
                "patch_disable_correction:",
                "speller/algebra/+:",
                "translator/strict_spelling: true",
                "translator/enable_correction: false",
            ):
                self.assertIn(token, fuzzy_yaml)
            for rule in psb.COMMON_FUZZY_ALGEBRA_RULES:
                self.assertIn(f"- {rule}", fuzzy_yaml)

            # 3. smart_fuzzy adds COMMON_FUZZY_ALGEBRA_RULES without strict_spelling
            out_fuzzy = root / "smart_fuzzy"
            psb.stage_simplified_candidate(
                upstream, ROOT / "data" / "dicts" / "curated", out_fuzzy, lock,
                verify_upstream_pins=False, correction_profile="smart_fuzzy",
            )
            fuzzy_schema = (out_fuzzy / "hagemi_pinyin_simp.schema.yaml").read_text(encoding="utf-8")
            self.assertIn("enable_correction: true", fuzzy_schema)
            self.assertNotIn("strict_spelling:", fuzzy_schema)
            for rule in psb.COMMON_FUZZY_ALGEBRA_RULES:
                self.assertIn(f"- {rule}", fuzzy_schema)

            # 4. smart_fuzzy_strict enables strict_spelling: true for phrase-only fuzzy
            out_strict = root / "smart_fuzzy_strict"
            psb.stage_simplified_candidate(
                upstream, ROOT / "data" / "dicts" / "curated", out_strict, lock,
                verify_upstream_pins=False, correction_profile="smart_fuzzy_strict",
            )
            strict_schema = (out_strict / "hagemi_pinyin_simp.schema.yaml").read_text(encoding="utf-8")
            self.assertIn("enable_correction: true", strict_schema)
            self.assertIn("strict_spelling: true", strict_schema)
            for rule in psb.COMMON_FUZZY_ALGEBRA_RULES:
                self.assertIn(f"- {rule}", strict_schema)

            # 5. Reject unknown correction profile
            with self.assertRaises(ValueError):
                psb.stage_simplified_candidate(
                    upstream, ROOT / "data" / "dicts" / "curated", root / "bad", lock,
                    verify_upstream_pins=False, correction_profile="ultra_magic",
                )


if __name__ == "__main__":
    unittest.main()
