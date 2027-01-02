"""Apply only Hagemi's audited native patch to a verified clean Weasel source."""
import json
import pathlib
import shutil
import subprocess
import sys
from check_weasel_runtime_identity import check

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
association_patch = root / "patches" / "weasel-native-association-fixture.patch"
subprocess.run(["git", "-C", str(vendor), "apply", "--check", str(association_patch)], check=True)
subprocess.run(["git", "-C", str(vendor), "apply", str(association_patch)], check=True)
identity_patch = root / "patches" / "weasel-runtime-identity.patch"
subprocess.run(["git", "-C", str(vendor), "apply", "--check", str(identity_patch)], check=True)
subprocess.run(["git", "-C", str(vendor), "apply", str(identity_patch)], check=True)
maintenance_patch = root / "patches" / "weasel-dict-maintenance-ui.patch"
subprocess.run(["git", "-C", str(vendor), "apply", "--check", str(maintenance_patch)], check=True)
subprocess.run(["git", "-C", str(vendor), "apply", str(maintenance_patch)], check=True)
subprocess.run([sys.executable, str(root / "tests" / "verify_dict_maintenance_ui_patch.py"),
                "--weasel-root", str(vendor), "--applied"], check=True)
runtime_gate_patch = root / "patches" / "weasel-shared-runtime-gate.patch"
subprocess.run(["git", "-C", str(vendor), "apply", "--check", str(runtime_gate_patch)], check=True)
subprocess.run(["git", "-C", str(vendor), "apply", str(runtime_gate_patch)], check=True)
worker_probe_patch = root / "patches" / "weasel-product-worker-probe.patch"
subprocess.run(["git", "-C", str(vendor), "apply", "--check", str(worker_probe_patch)], check=True)
subprocess.run(["git", "-C", str(vendor), "apply", str(worker_probe_patch)], check=True)
for name in ("HagemiProductWorkerProbe.hpp", "HagemiProductWorkerProbe.cpp"):
    shutil.copyfile(root / "native" / name, vendor / "WeaselServer" / name)
shutil.copyfile(root / "native" / "HagemiProductIdentity.hpp", vendor / "include" / "HagemiProductIdentity.hpp")
check(root, vendor)
shutil.copytree(root / "src", vendor / "hagemi" / "src")
for name in ("HagemiNativePreview.hpp", "HagemiNativePreview.cpp", "HagemiTsfScopeGuard.hpp"):
    shutil.copyfile(root / "native" / name, vendor / "WeaselTSF" / name)
print("Native experimental bridge sources prepared; no registration performed.")
