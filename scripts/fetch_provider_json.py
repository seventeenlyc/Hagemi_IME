"""Explicit, reproducible build-dependency fetch; never calls a model endpoint."""
import argparse
import hashlib
import os
import pathlib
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

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    args = parser.parse_args()
    for rel, local_name, expected, limit in FILES:
        target = args.output_dir / local_name
        if target.exists():
            if target.stat().st_size <= limit and verified(target.read_bytes(), expected):
                print(f"Verified existing {local_name}")
                continue
            raise SystemExit(f"Refusing mismatched existing dependency: {local_name}")
        with urllib.request.urlopen(BASE + rel, timeout=30) as response:
            data = response.read(limit+1)
        if len(data) > limit or not verified(data, expected):
            raise SystemExit(f"Pinned dependency content mismatch: {local_name}")
        target.parent.mkdir(parents=True, exist_ok=True)
        temp = target.with_suffix(target.suffix + ".tmp")
        with temp.open("xb") as f:
            f.write(data)
        os.replace(temp, target)
        print(f"Fetched and verified {local_name}")

if __name__ == "__main__":
    main()
