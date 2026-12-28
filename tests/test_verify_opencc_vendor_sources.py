"""Negative source-evidence test cases (no network)."""
import copy
import io
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import verify_opencc_vendor_sources as v


def archive(entries):
    b = io.BytesIO()
    with tarfile.open(fileobj=b, mode="w:gz") as t:
        for name, payload in entries:
            member = tarfile.TarInfo(name)
            if payload is None:
                member.type = tarfile.SYMTYPE
                member.linkname = "elsewhere"
                t.addfile(member)
            else:
                member.size = len(payload)
                t.addfile(member, io.BytesIO(payload))
    return b.getvalue()


class EvidenceTests(unittest.TestCase):
    def test_inventory(self):
        a = {"a/one.h": b"one", "a/dir/two.hpp": b"two"}
        b = {"b/one.h": b"one", "b/dir/two.hpp": b"two"}
        result, excluded = v.compare_headers(a, b, "a/", "b/", 2)
        self.assertEqual(excluded, {"vendor": [], "upstream": []})
        self.assertEqual([x["path"] for x in result], ["dir/two.hpp", "one.h"])
        for invalid in ({}, {"b/one.h": b"one"}, {**b, "b/three.h": b"x"},
                        {**b, "b/one.h": b"two"}, {"b/One.h": b"one", "b/dir/two.hpp": b"two"}):
            with self.assertRaises(ValueError):
                v.compare_headers(a, invalid, "a/", "b/", 2)

    def test_complete_subtree_and_exclusions(self):
        a = {"a/one.h": b"one", "a/Makefile.am": b"meta", "a/Makefile.in": b"generated"}
        b = {"b/one.h": b"one", "b/Makefile.am": b"meta"}
        result, excluded = v.compare_headers(a, b, "a/", "b/", 1,
                                             (("Makefile.am", "Makefile.in"), ("Makefile.am",)))
        self.assertEqual(len(result), 1)
        self.assertEqual([x["path"] for x in excluded["vendor"]], ["Makefile.am", "Makefile.in"])
        with self.assertRaises(ValueError):
            v.compare_headers({**a, "a/detail/extra.inl": b"x"}, b, "a/", "b/", 1,
                              (("Makefile.am", "Makefile.in"), ("Makefile.am",)))
        with self.assertRaises(ValueError):
            v.compare_headers({"a/one.h": b"one"}, b, "a/", "b/", 1,
                              (("Makefile.am", "Makefile.in"), ("Makefile.am",)))
        raw = archive([("root/include/one.h", b"one"), ("root/include/detail/extra.inl", b"x")])
        self.assertIn("include/detail/extra.inl", v.members(raw, "root", ("include/",)))

    def test_poc_lock_binding(self):
        original = v.load_lock()
        v.verify_poc_lock(original)
        for field, value in (("commit", "0" * 40), ("size", 1), ("sha256", "0" * 64),
                             ("repo", "example/other"), ("url", "https://example.invalid")):
            changed = copy.deepcopy(original)
            entry = next(x for x in changed["archives"] if x["name"] == "opencc.tar.gz")
            entry[field] = value
            with self.assertRaises(ValueError):
                v.verify_poc_lock(changed)
        changed = copy.deepcopy(original)
        changed["archives"].append(next(x for x in changed["archives"] if x["name"] == "opencc.tar.gz"))
        with self.assertRaises(ValueError):
            v.verify_poc_lock(changed)

    def test_member_selection_and_notice(self):
        raw = archive([("root/include/one.h", b"one"), ("root/test/a.h", b"ignored"),
                       ("root/LICENSE", b"notice")])
        self.assertEqual(v.members(raw, "root", ("include/",), ("LICENSE",)),
                         {"include/one.h": b"one", "LICENSE": b"notice"})

    def test_reject_unsafe_members(self):
        for entries in ([("root/include/one.h", None)],
                        [("root/include/one.h", b"1"), ("root/include/ONE.h", b"2")],
                        [("root/../escape.h", b"x")], [("foreign/include/one.h", b"x")],
                        [("root/include/one.h", b"1"), ("root/include/one.h", b"2")]):
            with self.subTest(entries=entries), self.assertRaises(ValueError):
                v.members(archive(entries), "root", ("include/",))

    def test_bounded_pin(self):
        with tempfile.TemporaryDirectory() as root:
            p = Path(root) / "data"
            p.write_bytes(b"good")
            self.assertEqual(v.checked_bytes(p, 4, v.sha(b"good")), b"good")
            for payload in (b"goof", b"goodx", b"goo"):
                p.write_bytes(payload)
                with self.assertRaises(ValueError):
                    v.checked_bytes(p, 4, v.sha(b"good"))

    def test_exact_retained_notice(self):
        for _, _, _, _, _, _, filename, size, digest in v.VENDORS:
            self.assertEqual(v.sha(v.checked_bytes(v.ROOT / "installer/licenses" / filename, size, digest)),
                             digest)


if __name__ == "__main__":
    unittest.main()
