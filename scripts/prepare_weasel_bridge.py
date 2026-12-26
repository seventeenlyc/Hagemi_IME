"""Apply only Hagemi's audited native patch to a verified clean Weasel source."""
import json
import pathlib
import shutil
import subprocess

root = pathlib.Path(__file__).resolve().parents[1]
vendor = root / "vendor" / "weasel"
lock = json.loads((root / "upstream.lock.json").read_text(encoding="utf-8"))
sha = subprocess.check_output(["git", "-C", str(vendor), "rev-parse", "HEAD"], text=True).strip()
if sha != lock["commit"]:
    raise SystemExit("Refusing bridge patch: upstream pin mismatch")
if subprocess.check_output(["git", "-C", str(vendor), "status", "--porcelain"], text=True).strip():
    raise SystemExit("Refusing bridge patch: upstream checkout is not clean")
patch = root / "patches" / "weasel-native-preview.patch"
subprocess.run(["git", "-C", str(vendor), "apply", "--check", str(patch)], check=True)
subprocess.run(["git", "-C", str(vendor), "apply", str(patch)], check=True)
shutil.copytree(root / "src", vendor / "hagemi" / "src")
for name in ("HagemiNativePreview.hpp", "HagemiNativePreview.cpp", "HagemiTsfScopeGuard.hpp"):
    shutil.copyfile(root / "native" / name, vendor / "WeaselTSF" / name)
print("Native experimental bridge sources prepared; no registration performed.")
