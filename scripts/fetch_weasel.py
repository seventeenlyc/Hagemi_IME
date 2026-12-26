"""Fetch pinned unmodified upstream into staging, then publish verified source."""
import json
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
lock = json.loads((root / "upstream.lock.json").read_text(encoding="utf-8"))
destination = root / "vendor" / "weasel"
if destination.exists():
    raise SystemExit("Refusing to modify existing vendor/weasel; verify or remove it manually.")
destination.parent.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix=".weasel-staging-", dir=destination.parent) as stage:
    staging = Path(stage) / "source"
    subprocess.run(["git", "clone", "--config", "core.autocrlf=false", "--depth", "1", "--branch", lock["tag"],
                    lock["repository"], str(staging)], check=True)
    sha = subprocess.check_output(["git", "-C", str(staging), "rev-parse", "HEAD"], text=True).strip()
    if sha != lock["commit"]:
        raise SystemExit(f"Upstream pin mismatch: expected {lock['commit']}, got {sha}")
    if destination.exists():
        raise SystemExit("Destination appeared while fetching; refusing to replace.")
    staging.rename(destination)
print(f"Pinned Weasel source verified: {sha}")
