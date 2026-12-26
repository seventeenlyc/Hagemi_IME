"""Real subprocess smoke; not a Windows TSF/transport integration test."""
import subprocess
import sys
from pathlib import Path

worker = str(Path(sys.argv[1]).resolve())
payload = b"PING\nS r1 1 1 unknown secret\nS r2 2 1 public ni\nS r3 -1 1 public ni\nS r4 1 18446744073709551616 public ni\n" + b"x" * 400 + b"\n"
r = subprocess.run([worker], input=payload, capture_output=True, timeout=5, check=True)
lines = r.stdout.decode("utf-8").splitlines()
assert lines[0] == "PONG", lines
assert lines[1] == "BLOCKED r1 1 1", lines
assert lines[2].startswith("OK r2 2 1 2\t"), lines
assert bytes.fromhex(lines[2].split("\t")[1]).decode("utf-8") == "你好呀", lines
assert lines[3:] == ["ERR", "ERR", "ERR"], lines
assert b"secret" not in r.stdout + r.stderr
assert not r.stderr
# A killed worker does not prevent starting a new process.
p = subprocess.Popen([worker], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
p.kill()
p.communicate(timeout=5)
r = subprocess.run([worker], input=b"PING\n", capture_output=True, timeout=5, check=True)
assert r.stdout.strip() == b"PONG"
# The default Worker binary never includes the provider fixture.
r = subprocess.run([worker], input=b"PROVIDER_FIXTURE\n", capture_output=True, timeout=5, check=True)
assert r.stdout.strip() == b"ERR" and not r.stderr
r = subprocess.run([worker], input=b"SETTINGS_FIXTURE_CALLS\n", capture_output=True, timeout=5, check=True)
assert r.stdout.strip() == b"ERR" and not r.stderr
r = subprocess.run([worker, "--settings-fixture-root", "unused"], input=b"PING\n",
                   capture_output=True, timeout=5)
assert r.returncode == 2 and not r.stdout and not r.stderr
print("worker process smoke: PASS")
