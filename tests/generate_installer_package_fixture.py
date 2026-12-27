"""Generate synthetic input files for the isolated Windows compiler smoke."""
import json
import sys
from pathlib import Path
from test_installer_package_slice import build_synthetic_pe

root = Path(sys.argv[1])
root.mkdir(exist_ok=False)
source = root / "source"
source.mkdir()
(source / "sample-x64.dll").write_bytes(build_synthetic_pe("x64", ["kernel32.dll"]))
(source / "sample-x86.dll").write_bytes(build_synthetic_pe("x86", ["kernel32.dll"]))
(root / "spec.json").write_text(json.dumps({"assets": [
    {"source_path":"sample-x64.dll", "target_path":"bin/x64/sample.dll", "arch":"x64"},
    {"source_path":"sample-x86.dll", "target_path":"bin/x86/sample.dll", "arch":"x86"}
]}), encoding="utf-8")
