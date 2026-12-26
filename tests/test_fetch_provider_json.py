import importlib.util
import io
import pathlib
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
