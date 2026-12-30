#!/usr/bin/env python3
"""Unit tests for scripts/modern_dict_build.py.

Must pass 100% under BOTH normal `python -m unittest` AND `python -O -m unittest`.
Never uses `assert` for test checks.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

SCRIPTS_DIR = Path(__file__).resolve().parents[1] / "scripts"
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import modern_dict_build as mdb

FIXED_SHA_A = "f37b542c8cc41e79682e5e3040154ce6e3f17ff8"
FIXED_SHA_B = "1111111111111111111111111111111111111111"


def _write_source(root: Path, rel: str, content: bytes) -> tuple[str, int]:
    dest = root / rel
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(content)
    return hashlib.sha256(content).hexdigest(), len(content)


def _source_entry(
    source_id: str,
    rel: str,
    sha256: str,
    byte_size: int,
    *,
    role: str = "candidate",
    category: str = "modern_tech",
    license_status: str = "synthetic_fixture",
    commit_sha: str = FIXED_SHA_B,
    origin: str = "synthetic_unit_test",
) -> dict:
    return {
        "source_id": source_id,
        "origin": origin,
        "commit_sha": commit_sha,
        "path": rel,
        "sha256": sha256,
        "byte_size": byte_size,
        "category": category,
        "role": role,
        "license_status": license_status,
        "license_spdx": "MIT",
        "license_reference": "synthetic fixture, no external source",
        "upstream_caveats": "synthetic only",
    }


class ModernDictBuildTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="test_hagemi_092_")
        self.tmp = Path(self._tmp.name)
        self.inputs = self.tmp / "inputs"
        self.inputs.mkdir()

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def _write_manifest(self, obj: dict) -> Path:
        p = self.tmp / "manifest.json"
        p.write_text(json.dumps(obj, ensure_ascii=False, indent=2), encoding="utf-8", newline="\n")
        return p

    def test_1_happy_path_deterministic_utf8_lf(self) -> None:
        base_sha, base_sz = _write_source(
            self.inputs, "base/common.tsv", "中国\tzhong guo\t5000\n".encode("utf-8")
        )
        cand_sha, cand_sz = _write_source(
            self.inputs,
            "cand/modern.tsv",
            "# synthetic modern words\n大模型\tda mo xing\t300\ttrue\n云原生\tyun yuan sheng\t200\n".encode("utf-8"),
        )
        manifest = self._write_manifest(
            {
                "schema_version": 1,
                "sources": [
                    _source_entry("base_01", "base/common.tsv", base_sha, base_sz, role="base", category="base_common", commit_sha=FIXED_SHA_A),
                    _source_entry("cand_01", "cand/modern.tsv", cand_sha, cand_sz, role="candidate", category="modern_tech"),
                ],
            }
        )
        out1 = self.tmp / "out1"
        out2 = self.tmp / "out2"
        r1 = mdb.build_modern_dict(manifest_path=manifest, input_root=self.inputs, output_dir=out1, allow_synthetic=True)
        r2 = mdb.build_modern_dict(manifest_path=manifest, input_root=self.inputs, output_dir=out2, allow_synthetic=True)

        b1 = (out1 / mdb.CANDIDATE_DICT_FILENAME).read_bytes()
        b2 = (out2 / mdb.CANDIDATE_DICT_FILENAME).read_bytes()
        self.assertEqual(b1, b2)
        self.assertEqual(r1["output_dict_sha256"], r2["output_dict_sha256"])
        self.assertFalse(b1.startswith(b"\xef\xbb\xbf"))
        self.assertNotIn(b"\r", b1)
        self.assertEqual(r1["candidate_entry_count"], 2)
        self.assertTrue(r1["source_license_status_is_caller_attestation_only"])

    def test_2_duplicate_primary_key_and_base_not_overwritten(self) -> None:
        base_sha, base_sz = _write_source(
            self.inputs, "base.tsv", "人工智能\tren gong zhi neng\t8000\n".encode("utf-8")
        )
        cand_sha, cand_sz = _write_source(
            self.inputs,
            "cand.tsv",
            "人工智能\tren gong zhi neng\t999999\n智能体\tzhi neng ti\t120\n智能体\tzhi neng ti\t350\n".encode("utf-8"),
        )
        manifest = self._write_manifest(
            {
                "schema_version": 1,
                "sources": [
                    _source_entry("base", "base.tsv", base_sha, base_sz, role="base", category="base_common"),
                    _source_entry("cand", "cand.tsv", cand_sha, cand_sz, role="candidate", category="modern_tech"),
                ],
            }
        )
        report = mdb.build_modern_dict(manifest_path=manifest, input_root=self.inputs, output_dir=self.tmp / "out", allow_synthetic=True)
        self.assertEqual(report["candidate_entry_count"], 1)
        self.assertEqual(report["skipped_duplicate_count"], 2)
        text = (self.tmp / "out" / mdb.CANDIDATE_DICT_FILENAME).read_text(encoding="utf-8")
        self.assertNotIn("人工智能\t", text)
        self.assertIn("智能体\tzhi neng ti\t120", text)

    def test_3_reject_duplicate_json_keys_floating_ref_unknown_origin_and_traversal(self) -> None:
        dup_path = self.tmp / "dup.json"
        dup_path.write_text('{"schema_version":1,"schema_version":1,"sources":[]}', encoding="utf-8")
        with self.assertRaisesRegex(mdb.DictBuildError, "duplicate JSON key"):
            mdb.load_and_validate_manifest(dup_path, allow_synthetic=True)

        sha, sz = _write_source(self.inputs, "a.tsv", "测试\tce shi\t10\n".encode("utf-8"))
        for bad_kwargs, pattern in (
            ({"commit_sha": "main"}, "floating or invalid commit_sha"),
            ({"origin": "unknown"}, "unknown or empty origin"),
            ({"rel": "../escape.tsv"}, "unsafe path segment"),
            ({"license_status": "unverified"}, "unauthorized or unverified license_status"),
        ):
            entry = _source_entry(
                "s1",
                bad_kwargs.get("rel", "a.tsv"),
                sha,
                sz,
                commit_sha=bad_kwargs.get("commit_sha", FIXED_SHA_B),
                origin=bad_kwargs.get("origin", "synthetic_unit_test"),
                license_status=bad_kwargs.get("license_status", "synthetic_fixture"),
            )
            m = self._write_manifest({"schema_version": 1, "sources": [entry]})
            with self.assertRaisesRegex(mdb.DictBuildError, pattern):
                mdb.build_modern_dict(manifest_path=m, input_root=self.inputs, output_dir=self.tmp / "o", allow_synthetic=True)

    def test_4_reject_symlink_escape(self) -> None:
        outside = self.tmp / "outside.tsv"
        raw = "外部\twai bu\t10\n".encode("utf-8")
        outside.write_bytes(raw)
        link = self.inputs / "link.tsv"
        try:
            link.symlink_to(outside)
        except OSError:
            self.skipTest("runner does not permit symlink creation")
        m = self._write_manifest(
            {
                "schema_version": 1,
                "sources": [_source_entry("s_link", "link.tsv", hashlib.sha256(raw).hexdigest(), len(raw))],
            }
        )
        with self.assertRaisesRegex(mdb.DictBuildError, "symlink"):
            mdb.build_modern_dict(manifest_path=m, input_root=self.inputs, output_dir=self.tmp / "o", allow_synthetic=True)

    def test_5_reject_sha256_size_mismatch_and_strict_license_mode(self) -> None:
        sha, sz = _write_source(self.inputs, "a.tsv", "测试\tce shi\t10\n".encode("utf-8"))
        m_bad_sha = self._write_manifest({"schema_version": 1, "sources": [_source_entry("s1", "a.tsv", "0" * 64, sz)]})
        with self.assertRaisesRegex(mdb.DictBuildError, "sha256 mismatch"):
            mdb.build_modern_dict(manifest_path=m_bad_sha, input_root=self.inputs, output_dir=self.tmp / "o1", allow_synthetic=True)

        m_bad_sz = self._write_manifest({"schema_version": 1, "sources": [_source_entry("s1", "a.tsv", sha, sz + 1)]})
        with self.assertRaisesRegex(mdb.DictBuildError, "byte_size mismatch"):
            mdb.build_modern_dict(manifest_path=m_bad_sz, input_root=self.inputs, output_dir=self.tmp / "o2", allow_synthetic=True)

        m_syn = self._write_manifest({"schema_version": 1, "sources": [_source_entry("s1", "a.tsv", sha, sz, license_status="synthetic_fixture")]})
        with self.assertRaisesRegex(mdb.DictBuildError, "unauthorized or unverified license_status"):
            mdb.build_modern_dict(manifest_path=m_syn, input_root=self.inputs, output_dir=self.tmp / "o3", allow_synthetic=False)

    def test_6_reject_bad_encoding_word_and_pinyin(self) -> None:
        for name, raw, pattern in (
            ("bom.tsv", b"\xef\xbb\xbf\xe6\xb5\x8b\tce\t1\n", "BOM"),
            ("crlf.tsv", "测\tce\t1\r\n".encode("utf-8"), "CRLF"),
            ("bad_utf8.tsv", b"\xff\xfe\tce\t1\n", "invalid UTF-8"),
            ("bad_word.tsv", "测:试\tce shi\t1\n".encode("utf-8"), "disallowed character"),
            ("bad_py.tsv", "测试\tce2 shi\t1\n".encode("utf-8"), "invalid toneless full pinyin"),
        ):
            sha, sz = _write_source(self.inputs, name, raw)
            m = self._write_manifest({"schema_version": 1, "sources": [_source_entry("s1", name, sha, sz)]})
            with self.assertRaisesRegex(mdb.DictBuildError, pattern):
                mdb.build_modern_dict(manifest_path=m, input_root=self.inputs, output_dir=self.tmp / f"o_{name}", allow_synthetic=True)

    def test_7_polyphone_conflict_blocks_unreviewed_only(self) -> None:
        sha, sz = _write_source(
            self.inputs,
            "poly.tsv",
            "银行\tyin hang\t100\tfalse\n银行\tyin xing\t50\ttrue\n重做\tchong zuo\t80\n".encode("utf-8"),
        )
        bsha, bsz = _write_source(self.inputs, "base.tsv", "中国\tzhong guo\t5000\n".encode("utf-8"))
        m = self._write_manifest({"schema_version": 1, "sources": [_source_entry("b", "base.tsv", bsha, bsz, role="base", category="base_common"), _source_entry("p1", "poly.tsv", sha, sz)]})
        report = mdb.build_modern_dict(manifest_path=m, input_root=self.inputs, output_dir=self.tmp / "out_poly", allow_synthetic=True)
        self.assertEqual(report["blocked_polyphone_count"], 2)
        self.assertIn("yin hang", {x["pinyin"] for x in report["blocked_polyphones"]})
        self.assertEqual(report["candidate_entry_count"], 1)

    def test_8_weight_cap_never_exceeds_base_common_word(self) -> None:
        base_sha, base_sz = _write_source(
            self.inputs, "base.tsv", "我们\two men\t200\n".encode("utf-8")
        )
        cand_sha, cand_sz = _write_source(
            self.inputs, "cand.tsv", "超热词\tchao re ci\t999999\n".encode("utf-8")
        )
        m = self._write_manifest(
            {
                "schema_version": 1,
                "sources": [
                    _source_entry("b", "base.tsv", base_sha, base_sz, role="base", category="base_common"),
                    _source_entry("c", "cand.tsv", cand_sha, cand_sz, role="candidate", category="modern_general"),
                ],
            }
        )
        mdb.build_modern_dict(manifest_path=m, input_root=self.inputs, output_dir=self.tmp / "out_cap", allow_synthetic=True)
        out_text = (self.tmp / "out_cap" / mdb.CANDIDATE_DICT_FILENAME).read_text(encoding="utf-8")
        # Lowest base_common word is 200 -> candidate MUST be capped at 199 (strictly < 200).
        self.assertIn("超热词\tchao re ci\t199", out_text)


    def test_9_existing_output_never_overwritten_and_minimum_enforced(self):
        bsha, bsz = _write_source(self.inputs, "base.tsv", "中国\tzhong guo\t200\n".encode())
        csha, csz = _write_source(self.inputs, "cand.tsv", "云原生\tyun yuan sheng\t99999\n".encode())
        b = _source_entry("b", "base.tsv", bsha, bsz, role="base", category="base_common")
        c = _source_entry("c", "cand.tsv", csha, csz)
        man = self._write_manifest({"schema_version": 1, "sources": [b, c]})
        out = self.tmp / "out"
        out.mkdir()
        victim = self.tmp / "sentinel"
        victim.write_bytes(b"unchanged")
        try:
            (out / mdb.CANDIDATE_DICT_FILENAME).symlink_to(victim)
        except OSError:
            (out / mdb.CANDIDATE_DICT_FILENAME).write_bytes(b"unchanged")
        with self.assertRaises(FileExistsError):
            mdb.build_modern_dict(manifest_path=man, input_root=self.inputs, output_dir=out, allow_synthetic=True)
        self.assertEqual(victim.read_bytes(), b"unchanged")
        bsha, bsz = _write_source(self.inputs, "base.tsv", "中国\tzhong guo\t1\n".encode())
        b.update(sha256=bsha, byte_size=bsz)
        man = self._write_manifest({"schema_version": 1, "sources": [b, c]})
        with self.assertRaisesRegex(mdb.DictBuildError, "minimum weight"):
            mdb.build_modern_dict(manifest_path=man, input_root=self.inputs, output_dir=self.tmp/"new", allow_synthetic=True)
        self.assertFalse((self.tmp/"new").exists())

    def test_10_missing_base_malformed_type_and_metadata(self):
        sha, sz = _write_source(self.inputs, "a.tsv", "测试\tce shi\t10\n".encode())
        c = _source_entry("s1", "a.tsv", sha, sz)
        for changes, reason in [
            ({}, "minimum weight"),
            ({"role": []}, "unsupported role"),
            ({"category": []}, "unsupported category"),
            ({"category": "base_common"}, "role/category mismatch"),
            ({"license_spdx": ""}, "missing license provenance"),
            ({"path": "CON.tsv"}, "unsafe path segment"),
        ]:
            man = self._write_manifest({"schema_version": 1, "sources": [dict(c, **changes)]})
            with self.assertRaisesRegex(mdb.DictBuildError, reason):
                mdb.build_modern_dict(manifest_path=man, input_root=self.inputs, output_dir=self.tmp/"new", allow_synthetic=True)
        self.assertFalse((self.tmp/"new").exists())

    def test_11_invalid_pinyin_and_syllable_count(self):
        bsha, bsz = _write_source(self.inputs, "base.tsv", "你好\tni hao\t1000\n".encode())
        base = _source_entry("b", "base.tsv", bsha, bsz, role="base", category="base_common")
        for text, reason in [("测试\tzzzzzz shi\t1\n", "invalid toneless full pinyin"),
                             ("中国\tzhong\t1\n", "one syllable per character")]:
            sha, sz = _write_source(self.inputs, "a.tsv", text.encode())
            man = self._write_manifest({"schema_version": 1, "sources": [base, _source_entry("s1","a.tsv",sha,sz)]})
            with self.assertRaisesRegex(mdb.DictBuildError, reason):
                mdb.build_modern_dict(manifest_path=man, input_root=self.inputs, output_dir=self.tmp/"out", allow_synthetic=True)
        self.assertFalse((self.tmp/"out").exists())

    def test_12_surrogate_metadata_no_partial_output(self):
        bsha, bsz = _write_source(self.inputs, "base.tsv", "你好\tni hao\t1000\n".encode())
        csha, csz = _write_source(self.inputs, "cand.tsv", "云原生\tyun yuan sheng\t100\n".encode())
        base = _source_entry("b", "base.tsv", bsha, bsz, role="base", category="base_common")
        cand = _source_entry("c", "cand.tsv", csha, csz)
        cand["upstream_caveats"] = chr(0xD800)
        manifest = self.tmp/"manifest.json"
        manifest.write_text(json.dumps({"schema_version":1,"sources":[base,cand]}, ensure_ascii=True),encoding="utf-8")
        with self.assertRaisesRegex(mdb.DictBuildError, "invalid Unicode"):
            mdb.build_modern_dict(manifest_path=manifest,input_root=self.inputs,output_dir=self.tmp/"out",allow_synthetic=True)
        self.assertFalse((self.tmp/"out").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
