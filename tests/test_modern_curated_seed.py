"""Candidate-only source checks; never deploy or measure Rime."""
import hashlib
from pathlib import Path
import re
import sys
import unicodedata
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from modern_dict_build import _parse_lexicon_bytes, POLYPHONE_REVIEW_CHARS

PINS = {
    "modern_general.tsv": (90, 2979, "adf13f77932371a268941e2d6ea4ffde69927a93a6e5d110eebc7fff2e8dc83d"),
    "modern_tech.tsv": (135, 4611, "f4edb4d8e8ee403fb860eaa64ce8b8c4088f5b2e0acb5805dce74fe8724ee5c1"),
}
DOC_SHA256 = "985416b24207815a06f3886d8cb13d93d7697b3e48c65f00f72568426923b9a7"


class CuratedSeedTest(unittest.TestCase):
    def test_fixed_sources_and_review_table(self):
        words = {}
        reviewed = {}
        for name, (count, size, digest) in PINS.items():
            raw = (ROOT / "data/dicts/curated" / name).read_bytes()
            self.assertEqual(len(raw), size)
            self.assertEqual(hashlib.sha256(raw).hexdigest(), digest)
            self.assertTrue(raw.endswith(b"\n"))
            lines = raw.decode("utf-8").splitlines()
            parsed = _parse_lexicon_bytes(raw, name)
            self.assertEqual(len(lines), count)
            self.assertEqual(len(parsed), count)
            for line, (word, pinyin, priority, review) in zip(lines, parsed):
                self.assertRegex(word, r"^[\u4e00-\u9fff]{2,8}$")
                self.assertEqual(unicodedata.normalize("NFC", word), word)
                self.assertEqual(line.split("\t")[0], word)
                self.assertIn(priority, range(1, 101))
                self.assertNotIn(word, words)
                words[word] = pinyin
                needs_review = bool(set(word) & POLYPHONE_REVIEW_CHARS)
                self.assertEqual(review, needs_review)
                self.assertEqual(line, f"{word}\t{pinyin}\t{priority}" + ("\ttrue" if review else ""))
                if review:
                    reviewed[word] = (pinyin, priority)
        self.assertEqual(len(words), 225)
        self.assertEqual(len(reviewed), 42)
        self.assertEqual(words["命令行工具"], "ming ling hang gong ju")

        raw_doc = (ROOT / "docs/MODERN_CURATED_SEED.md").read_bytes()
        self.assertEqual(hashlib.sha256(raw_doc).hexdigest(), DOC_SHA256)
        doc = raw_doc.decode("utf-8")
        self.assertIn("拟沿用项目现有许可 `GPL-3.0`", doc)
        self.assertNotIn("GPL-3.0-or-later", doc)
        table = {}
        for line in doc.splitlines():
            match = re.fullmatch(r"\| `([^\x60]+)` \| `([^\x60]+)` \| ([0-9]+) \| (.+) \|", line)
            if not match:
                continue
            word, pinyin, priority, rationale = match.groups()
            self.assertNotIn(word, table)
            table[word] = (pinyin, int(priority))
            readings = dict(re.findall(r"([\u4e00-\u9fff])→([a-zāáǎàēéěèīíǐìōóǒòūúǔùǖǘǚǜü]+)", rationale))
            self.assertEqual(set(readings), set(word) & POLYPHONE_REVIEW_CHARS)
            for char, syllable in zip(word, pinyin.split(" ")):
                if char in readings:
                    # Remove tone marks, preserve the distinction represented by v.
                    decomp = unicodedata.normalize("NFD", readings[char].replace("ü", "v"))
                    plain = "".join(c for c in decomp if not unicodedata.combining(c))
                    self.assertEqual(syllable, plain, word)
        self.assertEqual(table, reviewed)


if __name__ == "__main__":
    unittest.main()
