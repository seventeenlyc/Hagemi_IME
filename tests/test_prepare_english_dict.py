#!/usr/bin/env python3
"""Offline contract and negative security tests for scripts/prepare_english_dict.py."""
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

import prepare_english_dict as ped


class TestPrepareEnglishDict(unittest.TestCase):
    def test_repo_lock_license_and_curated_pass(self) -> None:
        report = ped.verify_lock_and_licenses(ROOT)
        self.assertEqual(report["scope"], "english_dictionary_candidate")
        self.assertIs(report["production_release_ready"], False)
        self.assertEqual(report["min_word_length"], 4)
        self.assertEqual(report["max_scowl_level"], 60)
        self.assertEqual(report["upstream_repo"], "en-wl/wordlist")
        self.assertEqual(report["curated_english_count"], ped.CURATED_ENGLISH_PIN[1])

    def test_lock_negative_guards(self) -> None:
        lock = ped.load_json_strict(ped.LOCK_PATH)

        bad_repo = copy.deepcopy(lock)
        bad_repo["upstream_source"]["repo"] = "first20hours/google-10000-english"
        with self.assertRaises(ValueError):
            ped.validate_lock_schema(bad_repo)

        bad_len = copy.deepcopy(lock)
        bad_len["min_word_length"] = 3
        with self.assertRaises(ValueError):
            ped.validate_lock_schema(bad_len)

        bad_prod = copy.deepcopy(lock)
        bad_prod["production_release_ready"] = True
        with self.assertRaises(ValueError):
            ped.validate_lock_schema(bad_prod)

        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "dup.json"
            p.write_text('{"a": 1, "a": 2}\n', encoding="utf-8")
            with self.assertRaises(ValueError):
                ped.load_json_strict(p)

    def test_reject_tampered_license(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            (repo / "installer" / "licenses").mkdir(parents=True)
            (repo / "data" / "dicts" / "curated").mkdir(parents=True)
            shutil.copyfile(ROOT / "installer" / "english_dict.lock.json", repo / "installer" / "english_dict.lock.json")
            shutil.copyfile(ROOT / "data" / "dicts" / "curated" / "english_modern.tsv",
                            repo / "data" / "dicts" / "curated" / "english_modern.tsv")
            (repo / "installer" / "licenses" / ped.LICENSE_NAME).write_bytes(b"tampered\n")
            with self.assertRaises(ValueError):
                ped.verify_lock_and_licenses(repo)

    def test_build_filters_short_words_au_rare_and_overlays_curated(self) -> None:
        lock = ped.load_json_strict(ped.LOCK_PATH)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            up = root / "up"
            up.mkdir()
            (up / "scowl-pre.txt").write_text(
                "35 [12dicts]: a <n>\n"
                "35 [12dicts]: cat <n>: cats\n"
                "35 [12dicts]: hello <intj>\n"
                "35 [12dicts]: Hello <n>\n"
                "35 [12dicts]: English <n>\n"
                "50 [AU]: aussieonly <n>\n"
                "70 [moby]: ultraobscure <n>\n"
                "35 [12dicts]: foo-bar <n>\n"
                "35 [12dicts]: can't <v>\n"
                "35 [12dicts]: python <n>: pythons\n",
                encoding="utf-8",
                newline="\n",
            )
            (up / "hacker").write_text(
                "#:: merge (hacker)\n"
                "50: AI <n/abbr>: AIs\n"
                "50: admin <n>: admins-\n"
                "50: bandwidth <n>\n",
                encoding="utf-8",
                newline="\n",
            )
            (up / "Copyright").write_text("synthetic\n", encoding="utf-8", newline="\n")

            out = root / "out"
            rep = ped.build_english_dictionary(
                up,
                ROOT / "data" / "dicts" / "curated" / "english_modern.tsv",
                out,
                lock,
                verify_upstream_pins=False,
                check_curated_pin=True,
            )
            self.assertEqual(rep["min_word_length"], 4)
            dict_text = (out / "hagemi_english.dict.yaml").read_text(encoding="utf-8")
            schema_text = (out / "hagemi_english.schema.yaml").read_text(encoding="utf-8")
            self.assertIn("schema_id: hagemi_english", schema_text)
            self.assertIn("dictionary: hagemi_english", schema_text)

            # Parse every dictionary entry and enforce len >= 4 and clean ASCII
            entries = {}
            in_body = False
            for line in dict_text.splitlines():
                if line == "...":
                    in_body = True
                    continue
                if not in_body or not line.strip():
                    continue
                disp, code, weight = line.split("\t")
                self.assertGreaterEqual(len(code), 4, f"Short word leaked: {line}")
                self.assertEqual(code, disp.lower())
                entries[code] = (disp, int(weight))

            # Short words (<4), AU-only, rare (>60), hyphenated/apostrophe MUST be excluded
            for forbidden in ("a", "cat", "ai", "ais", "aussieonly", "ultraobscure", "foo-bar", "can't"):
                self.assertNotIn(forbidden, entries)
            # Inflected 4+ words, lowercase preference, TitleCase proper noun, hacker, curated overlay
            self.assertEqual(entries["cats"][0], "cats")
            self.assertEqual(entries["hello"][0], "hello")
            self.assertEqual(entries["english"][0], "English")
            self.assertEqual(entries["admin"][0], "admin")
            self.assertEqual(entries["admins"][0], "admins")
            self.assertEqual(entries["bandwidth"][0], "bandwidth")
            self.assertEqual(entries["python"][0], "Python")  # curated canonical casing override
            self.assertEqual(entries["github"][0], "GitHub")
            self.assertEqual(entries["antigravity"][0], "Antigravity")

            # Reject short curated word
            bad_tsv = root / "bad.tsv"
            bad_tsv.write_text("API\tapi\t900\ttech_term\n", encoding="utf-8", newline="\n")
            with self.assertRaises(ValueError):
                ped.load_curated_english(bad_tsv, check_pin=False)


if __name__ == "__main__":
    unittest.main()
