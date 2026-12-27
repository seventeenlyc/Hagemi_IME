"""Explicit, reproducible build-dependency fetch; never calls a model endpoint."""
import argparse
import hashlib
import http.client
import os
import pathlib
import ssl
import tempfile
import time
import urllib.error
import urllib.request

BASE = "https://raw.githubusercontent.com/nlohmann/json/v3.12.0/"
FILES = (
    ("single_include/nlohmann/json.hpp", "nlohmann/json.hpp",
     "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63", 1_100_000),
    ("LICENSE.MIT", "LICENSE.MIT",
     "46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603", 4096),
)

def verified(data, expected):
    return hashlib.sha256(data).hexdigest() == expected

# Retry only transient responses from the same pinned URL.
_RETRYABLE_HTTP_STATUS = frozenset((429, 500, 502, 503, 504))
_RETRY_DELAYS_SECONDS = (1, 2, 4)

def fetch_bounded(url, limit):
    for attempt in range(len(_RETRY_DELAYS_SECONDS) + 1):
        try:
            with urllib.request.urlopen(url, timeout=30) as response:
                return response.read(limit + 1)
        except urllib.error.HTTPError as exc:
            status = exc.code
            exc.close()
            if status not in _RETRYABLE_HTTP_STATUS or attempt == len(_RETRY_DELAYS_SECONDS):
                raise
            delay = _RETRY_DELAYS_SECONDS[attempt]
            print(f"Transient dependency HTTP {status}; retrying in {delay}s")
            time.sleep(delay)
        except (urllib.error.URLError, TimeoutError, ConnectionError, http.client.IncompleteRead) as exc:
            # Certificate errors are a trust failure, not a transient outage.
            if isinstance(exc, ssl.SSLError) or isinstance(getattr(exc, "reason", None), ssl.SSLError):
                raise
            if attempt == len(_RETRY_DELAYS_SECONDS):
                raise
            delay = _RETRY_DELAYS_SECONDS[attempt]
            print(f"Transient dependency connection failure; retrying in {delay}s")
            time.sleep(delay)

def publish_verified(target, data, expected):
    """Use an owned unique temporary file; never adopt or delete stale .tmp files."""
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, name = tempfile.mkstemp(prefix=f".{target.name}.", suffix=".tmp", dir=target.parent)
    temp = pathlib.Path(name)
    try:
        with os.fdopen(fd, "wb") as output:
            output.write(data)
        # Windows rename fails if the destination exists. POSIX rename can
        # overwrite it, so publish through a same-directory hard link there.
        publish_no_replace = os.rename if os.name == "nt" else os.link
        try:
            publish_no_replace(temp, target)
        except FileExistsError:
            if target.is_symlink():
                raise SystemExit(f"Refusing symlink dependency: {target.name}")
            if (not target.is_file() or target.stat().st_size != len(data)
                    or not verified(target.read_bytes(), expected)):
                raise SystemExit(f"Refusing mismatched existing dependency: {target.name}")
    finally:
        temp.unlink(missing_ok=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    args = parser.parse_args()
    for rel, local_name, expected, limit in FILES:
        target = args.output_dir / local_name
        if target.is_symlink():
            raise SystemExit(f"Refusing symlink dependency: {local_name}")
        if target.exists():
            if target.stat().st_size <= limit and verified(target.read_bytes(), expected):
                print(f"Verified existing {local_name}")
                continue
            raise SystemExit(f"Refusing mismatched existing dependency: {local_name}")
        data = fetch_bounded(BASE + rel, limit)
        if len(data) > limit or not verified(data, expected):
            raise SystemExit(f"Pinned dependency content mismatch: {local_name}")
        publish_verified(target, data, expected)
        print(f"Fetched and verified {local_name}")

if __name__ == "__main__":
    main()
