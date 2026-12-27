import hashlib
import io
import pathlib
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "scripts"))
import verify_librime_rebuild_inputs as v


def fixture(rows):
    stream = io.BytesIO()
    with tarfile.open(fileobj=stream, mode="w:gz") as archive:
        for name, kind, data in rows:
            info = tarfile.TarInfo(name)
            info.type = kind
            info.size = len(data)
            if kind == tarfile.SYMTYPE:
                info.linkname = "../out"
            archive.addfile(info, io.BytesIO(data) if kind == tarfile.REGTYPE else None)
    return stream.getvalue()


LICENSE = b"license\n"
REF = {"path": "LICENSE", "size": len(LICENSE), "sha256": hashlib.sha256(LICENSE).hexdigest(),
       "git_blob_sha1": hashlib.sha1(b"blob "+str(len(LICENSE)).encode()+b"\0"+LICENSE).hexdigest()}
ROWS = [("source", tarfile.DIRTYPE, b""), ("source/LICENSE", tarfile.REGTYPE, LICENSE),
        ("source/src", tarfile.DIRTYPE, b""), ("source/src/main.c", tarfile.REGTYPE, b"int main(void){}")]


def entry(data, rows=ROWS):
    return {"name": "fixture.tar.gz", "root": "source", "format": "tar.gz",
            "commit": "a" * 40, "role": "poc_runtime", "sha256": hashlib.sha256(data).hexdigest(),
            "size": len(data), "member_count": len(rows),
            "uncompressed_file_bytes": sum(len(x[2]) for x in rows if x[1] == tarfile.REGTYPE),
            "license_members": [REF]}


class ArchiveTests(unittest.TestCase):
    def test_real_manifest_limits(self):
        lock = v.load_lock()
        self.assertFalse(lock["production_release_ready"])
        self.assertFalse(lock["complete_corresponding_source_verified"])
        self.assertFalse(lock["enable_librime_lua"])
        self.assertEqual(len(lock["archives"]), 10)
        self.assertEqual(sum(a["role"] == "poc_runtime" for a in lock["archives"]), 8)

    def test_valid_and_mutated_archive(self):
        data = fixture(ROWS)
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory).resolve() / "fixture.tar.gz"
            path.write_bytes(data)
            self.assertEqual(v.verify_archive(path, entry(data))["licenses"], {"LICENSE": REF["sha256"]})
            path.write_bytes(data[:-1] + bytes([data[-1]^1]))
            with patch.object(v, "verify_tar") as decoder:
                with self.assertRaisesRegex(ValueError, "archive digest mismatch"):
                    v.verify_archive(path, entry(data))
                decoder.assert_not_called()

    def test_tar_requires_exact_license_and_shape(self):
        missing = ROWS[:1] + ROWS[2:]
        raw = fixture(missing)
        with self.assertRaisesRegex(ValueError, "license missing"):
            v.verify_tar(io.BytesIO(raw), entry(raw, missing))
        corrupt = [ROWS[0], ("source/LICENSE", tarfile.REGTYPE, b"X"+LICENSE[1:]), *ROWS[2:]]
        raw = fixture(corrupt)
        with self.assertRaisesRegex(ValueError, "license member digest mismatch"):
            v.verify_tar(io.BytesIO(raw), entry(raw, corrupt))
        raw = fixture(ROWS)
        wrong = {**entry(raw), "uncompressed_file_bytes": 1}
        with self.assertRaisesRegex(ValueError, "bytes exceeded"):
            v.verify_tar(io.BytesIO(raw), wrong)

    def test_unsafe_members_and_windows_collision(self):
        for name in ("source/../escape", "/source/file", "source/CON.txt",
                     "source/file.", "source/f:stream", "source/f\\path", "other/file"):
            with self.subTest(name=name):
                rows = ROWS + [(name, tarfile.REGTYPE, b"a")]
                raw = fixture(rows)
                with self.assertRaises(ValueError):
                    v.verify_tar(io.BytesIO(raw), entry(raw, rows))
        for extra in (("source/LICENSE", tarfile.REGTYPE, LICENSE),
                      ("source/license", tarfile.REGTYPE, LICENSE),
                      ("source/link", tarfile.SYMTYPE, b""),
                      ("source/LICENSE/x", tarfile.REGTYPE, b"z")):
            with self.subTest(extra=extra):
                rows = ROWS + [extra]
                raw = fixture(rows)
                with self.assertRaises(ValueError):
                    v.verify_tar(io.BytesIO(raw), entry(raw, rows))

    def test_boost_verified_before_external_decoder(self):
        data = b"fixture archive only"
        e = {**entry(data), "name": "boost_1_92_0.7z", "format": "7z"}
        with tempfile.TemporaryDirectory() as directory:
            p = pathlib.Path(directory).resolve()/e["name"]
            p.write_bytes(data)
            with patch.object(v.subprocess, "run") as call:
                call.return_value.stdout = LICENSE
                self.assertEqual(v.verify_archive(p,e)["licenses"], {"LICENSE":REF["sha256"]})
                call.assert_called_once()
                p.write_bytes(data[:-1]+b"!")
                call.reset_mock()
                with self.assertRaisesRegex(ValueError,"archive digest mismatch"):
                    v.verify_archive(p,e)
                call.assert_not_called()


if __name__ == "__main__":
    unittest.main()

