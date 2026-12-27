import importlib.util
import hashlib
import http.client
import io
import pathlib
import ssl
import sys
import tempfile
import unittest
import urllib.error
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location(
    "fetch_provider_json", pathlib.Path(__file__).resolve().parents[1] / "scripts" / "fetch_provider_json.py")
fetcher = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fetcher)

URL = fetcher.BASE + "single_include/nlohmann/json.hpp"
PUBLISH_METHOD = "rename" if fetcher.os.name == "nt" else "link"

def status(code):
    return urllib.error.HTTPError(URL, code, "fixture", {}, io.BytesIO())

class FetchTests(unittest.TestCase):
    def fetch(self, responses, limit=3):
        with patch.object(fetcher.urllib.request, "urlopen", side_effect=responses) as opening, \
             patch.object(fetcher.time, "sleep") as sleeping:
            result = fetcher.fetch_bounded(URL, limit)
            return result, opening.call_args_list, sleeping.call_args_list

    def test_success(self):
        data, opens, sleeps = self.fetch([io.BytesIO(b"abc")])
        self.assertEqual(data, b"abc")
        self.assertEqual(len(opens), 1)
        self.assertEqual(len(sleeps), 0)
        self.assertEqual(opens[0].args, (URL,))
        self.assertEqual(opens[0].kwargs, {"timeout": 30})

    def test_transient_statuses_retry_same_url(self):
        for code in (429, 500, 502, 503, 504):
            with self.subTest(code=code):
                data, opens, sleeps = self.fetch([status(code), status(code), status(code), io.BytesIO(b"abc")])
                self.assertEqual(data, b"abc")
                self.assertEqual(len(opens), 4)
                self.assertTrue(all(call.args == (URL,) and call.kwargs == {"timeout": 30} for call in opens))
                self.assertEqual([call.args[0] for call in sleeps], [1, 2, 4])

    def test_exhaustion(self):
        with patch.object(fetcher.urllib.request, "urlopen", side_effect=[status(503) for _ in range(4)]) as opening, \
             patch.object(fetcher.time, "sleep") as sleeping:
            with self.assertRaises(urllib.error.HTTPError):
                fetcher.fetch_bounded(URL, 3)
            self.assertEqual(opening.call_count, 4)
            self.assertEqual(sleeping.call_count, 3)

    def test_no_retry_nontransient(self):
        for code in (401, 403, 404):
            with self.subTest(code=code), patch.object(fetcher.urllib.request, "urlopen", side_effect=status(code)) as opening, \
                 patch.object(fetcher.time, "sleep") as sleeping:
                with self.assertRaises(urllib.error.HTTPError):
                    fetcher.fetch_bounded(URL, 3)
                self.assertEqual(opening.call_count, 1)
                sleeping.assert_not_called()

    def test_transient_connection_errors(self):
        for err in (urllib.error.URLError("temporary DNS failure"), TimeoutError(),
                    ConnectionResetError(), http.client.IncompleteRead(b"a")):
            with self.subTest(error=err):
                data, opens, sleeps = self.fetch([err, io.BytesIO(b"abc")])
                self.assertEqual(data, b"abc")
                self.assertEqual(len(opens), 2)
                self.assertEqual([call.args[0] for call in sleeps], [1])

    def test_tls_failure_not_retried(self):
        with patch.object(fetcher.urllib.request, "urlopen",
                          side_effect=urllib.error.URLError(ssl.SSLError("certificate"))) as opening, \
             patch.object(fetcher.time, "sleep") as sleeping:
            with self.assertRaises(urllib.error.URLError):
                fetcher.fetch_bounded(URL, 3)
            opening.assert_called_once()
            sleeping.assert_not_called()

    def test_stale_tmp_does_not_block_or_get_deleted(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            target = root / "dependency.txt"
            stale = root / "dependency.txt.tmp"
            stale.write_bytes(b"previous crash")
            digest = hashlib.sha256(b"abc").hexdigest()
            fetcher.publish_verified(target, b"abc", digest)
            self.assertEqual(target.read_bytes(), b"abc")
            self.assertEqual(stale.read_bytes(), b"previous crash")
            self.assertEqual(sorted(p.name for p in root.iterdir()), ["dependency.txt", "dependency.txt.tmp"])

    def test_competing_writer_is_never_replaced(self):
        data = b"abc"
        digest = hashlib.sha256(data).hexdigest()
        replace = fetcher.os.replace
        publish_no_replace = getattr(fetcher.os, PUBLISH_METHOD)
        for competing in (data, b"xyz"):
            with self.subTest(competing=competing), tempfile.TemporaryDirectory() as directory:
                root = pathlib.Path(directory)
                target = root / "dependency.txt"

                def publish_with_competitor(operation):
                    def publish(source, destination):
                        destination.write_bytes(competing)
                        return operation(source, destination)
                    return publish

                with patch.object(fetcher.os, "replace", side_effect=publish_with_competitor(replace)), \
                     patch.object(fetcher.os, PUBLISH_METHOD, side_effect=publish_with_competitor(publish_no_replace)):
                    if competing == data:
                        fetcher.publish_verified(target, data, digest)
                    else:
                        with self.assertRaisesRegex(SystemExit, "mismatched existing dependency"):
                            fetcher.publish_verified(target, data, digest)
                self.assertEqual(target.read_bytes(), competing)
                self.assertEqual(list(root.iterdir()), [target])

    def test_failed_publish_cleans_owned_temp(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            digest = hashlib.sha256(b"abc").hexdigest()
            target = root / "dependency.txt"
            with patch.object(fetcher.os, PUBLISH_METHOD, side_effect=OSError("fixture")):
                with self.assertRaises(OSError):
                    fetcher.publish_verified(target, b"abc", digest)
            self.assertEqual(list(root.iterdir()), [])

    def test_read_is_bounded(self):
        data, opens, sleeps = self.fetch([io.BytesIO(b"abcde")])
        self.assertEqual(data, b"abcd")

    def test_digest_mismatch_fails(self):
        with tempfile.TemporaryDirectory() as directory, \
             patch.object(sys, "argv", ["fetch_provider_json.py", "--output-dir", directory]), \
             patch.object(fetcher.urllib.request, "urlopen", return_value=io.BytesIO(b"wrong")) as opening, \
             patch.object(fetcher.time, "sleep") as sleeping:
            with self.assertRaisesRegex(SystemExit, "Pinned dependency content mismatch"):
                fetcher.main()
            self.assertEqual(opening.call_count, 1)
            sleeping.assert_not_called()
            self.assertEqual(list(pathlib.Path(directory).iterdir()), [])

if __name__ == "__main__":
    unittest.main()
