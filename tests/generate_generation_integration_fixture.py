"""Use the actual staging audit and generation-manifest CLI on synthetic PE assets."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from test_installer_package_slice import build_synthetic_pe

repo=Path(__file__).resolve().parents[1]
root=Path(sys.argv[1])
root.mkdir(exist_ok=False)
source=root/"source"
source.mkdir()
(source/"sample-x64.dll").write_bytes(build_synthetic_pe("x64",["kernel32.dll"]))
(source/"sample-x86.dll").write_bytes(build_synthetic_pe("x86",["kernel32.dll"]))
(source/"note.txt").write_bytes(b"generation fixture note\n")
spec=root/"spec.json"
spec.write_text(json.dumps({"assets":[
    {"source_path":"sample-x64.dll","target_path":"Bin/X64/Sample.dll","arch":"x64"},
    {"source_path":"sample-x86.dll","target_path":"Bin/X86/Sample.dll","arch":"x86"},
    {"source_path":"note.txt","target_path":"Data/Nested/note.txt","arch":"data"},
]}),encoding="utf-8")
stage=root/"stage"
subprocess.run([sys.executable,str(repo/"scripts/installer_package_slice.py"),str(spec),
                "--source-root",str(source),"--stage-dir",str(stage)],
               check=True,stdout=subprocess.DEVNULL)
manifest=stage/"payload"/"generation.manifest"
result=subprocess.check_output([sys.executable,str(repo/"scripts/generate_generation_manifest.py"),
                               str(stage/"manifest.json"),str(manifest)],text=True)
out=json.loads(result)
if out.get("production_release_ready") is not False or out["manifest_sha256"]!=hashlib.sha256(manifest.read_bytes()).hexdigest():
    raise RuntimeError("integration fixture manifest evidence mismatch")
print(out["manifest_sha256"])
