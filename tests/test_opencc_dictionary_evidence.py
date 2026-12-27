import copy
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"scripts"))
import opencc_dictionary_evidence as v


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.path=Path(self.temp.name)/"dict.txt"

    def canonical(self,data):
        self.path.write_bytes(data)
        return v.canonical(self.path)

    def test_order_newline_only(self):
        a=self.canonical("乙\t甲 乙\r\n# comment\r\n甲\t甲\r\n".encode())
        b=self.canonical("甲\t甲\n乙\t甲 乙\n".encode())
        self.assertEqual(a,b)
        self.assertEqual(a["entries"],2)
        self.assertNotEqual(a,self.canonical("甲\t甲\n乙\t乙 甲\n".encode()))

    def test_invalid(self):
        for b in (b"",b"a\tb\na\tc\n",b"a\t\n",b"a\tb  c\n",b"a\tb\tc\n",b"a\tb\x00\n",b"\xff"):
            with self.subTest(b=b),self.assertRaises((ValueError,UnicodeError)):
                self.canonical(b)

    def report(self,arch):
        names=[n+".ocd2" for n in sorted(v.NAMES)]
        return {"arch":arch,"git_sha":"a"*64,"production_release_ready":False,
                "complete_corresponding_source_verified":False,
                "generated_opencc_data":[{"path":n,"sha256":"b"*64,"size":12} for n in names+[n+".json" for n in sorted(v.CONFIGS)]],
                "opencc_dictionary_semantics":{n:{"entries":1,"semantic_sha256":"c"*64} for n in names}}

    def test_binary_difference_retained(self):
        a,b=self.report("x86"),self.report("x64")
        a["generated_opencc_data"][0]["sha256"]="d"*64
        r=v.compare(a,b,"a"*64)
        self.assertTrue(r["dictionary_semantics_equal"])
        self.assertFalse(r["cross_architecture_binary_loading_verified"])
        self.assertFalse(r["production_release_ready"])
        self.assertEqual(r["binary_data_differ"],[a["generated_opencc_data"][0]["path"]])

    def test_semantic_mismatch(self):
        a,b=self.report("x86"),self.report("x64")
        next(iter(a["opencc_dictionary_semantics"].values()))["semantic_sha256"]="d"*64
        with self.assertRaises(ValueError):v.compare(a,b,"a"*64)

    def test_missing_or_wrong_identity(self):
        a,b=self.report("x86"),self.report("x64")
        a["git_sha"]="b"*64
        with self.assertRaises(ValueError):v.compare(a,b,"a"*64)
        a=self.report("x86")
        a["opencc_dictionary_semantics"].pop(next(iter(a["opencc_dictionary_semantics"])))
        with self.assertRaises(ValueError):v.compare(a,b,"a"*64)

    def test_config_diff_and_duplicate(self):
        a,b=self.report("x86"),self.report("x64")
        a["generated_opencc_data"][-1]["size"]=2
        with self.assertRaises(ValueError):v.compare(a,b,"a"*64)
        a=self.report("x86")
        a["generated_opencc_data"].append(copy.copy(a["generated_opencc_data"][0]))
        with self.assertRaises(ValueError):v.compare(a,b,"a"*64)

    def test_identical_missing_config(self):
        a,b=self.report("x86"),self.report("x64")
        for r in (a,b):
            r["generated_opencc_data"].pop()
        with self.assertRaises(ValueError):v.compare(a,b,"a"*64)

    def test_duplicate_json_keys(self):
        for raw in (b'{"arch":"x86","arch":"x64"}', b'{"opencc_dictionary_semantics":{"a":{},"a":{}}}'):
            self.path.write_bytes(raw)
            with self.assertRaises(ValueError):v.read_report(self.path)


if __name__=="__main__":
    unittest.main()
