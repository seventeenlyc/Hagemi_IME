"""Fetch the pinned, unmodified upstream source into a new isolated checkout."""
import json
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
lock = json.loads((root / "upstream.lock.json").read_text(encoding="utf-8"))
destination = root / "vendor" / "weasel"
if destination.exists():
    raise SystemExit("Refusing to modify existing vendor/weasel; verify or remove it manually.")
destination.parent.mkdir(parents=True, exist_ok=True)
subprocess.run(["git", "clone", "--depth", "1", "--branch", lock["tag"], lock["repository"], str(destination)], check=True)
sha = subprocess.check_output(["git", "-C", str(destination), "rev-parse", "HEAD"], text=True).strip()
if sha != lock["commit"]:
    raise SystemExit(f"Upstream pin mismatch: expected {lock['commit']}, got {sha}")
print(f"Pinned Weasel source verified: {sha}")
