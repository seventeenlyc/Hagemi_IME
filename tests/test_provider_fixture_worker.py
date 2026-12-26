"""Verify actual executable uses the offline provider_runtime fixture."""
import subprocess
import sys
from pathlib import Path

worker = str(Path(sys.argv[1]).resolve())

def call(payload):
    r = subprocess.run([worker], input=payload, capture_output=True, check=True, timeout=5)
    assert not r.stderr, r.stderr
    assert b"fixture-openai-no-service" not in r.stdout
    assert b"fixture-gemini-no-service" not in r.stdout
    assert b"sample_private" not in r.stdout
    return r.stdout.decode("utf-8").splitlines()

def candidates(row, header):
    fields = row.split("\t")
    assert fields[0] == header
    return [bytes.fromhex(x).decode("utf-8") for x in fields[1:]]

rows = call(b"PROVIDER_FIXTURE\nS blocked 1 1 unknown sample_private\nS invalid 0 1 public ni\nS invalid2 1 0 public ni\nS invalid3 1 1 public ni_hao\nS oa 5 3 public ni\nS replay 5 3 public ni\n")
assert rows[:5] == ["OFFLINE_REAL_WIRE_FIXTURE_V1", "BLOCKED blocked 1 1", "ERR", "ERR", "ERR"], rows
assert candidates(rows[5], "OK oa 5 3 2") == ["你好呀", "你好，请问"]
assert rows[6:] == ["ERR"], rows
rows = call(b"S gem 1 2 public ai\n")
assert candidates(rows[0], "OK gem 1 2 2") == ["AI 助手", "AI 输入法"]
assert call(b"S empty 2 1 public zzz\n") == ["OK empty 2 1 0"]
print("Actual offline provider runtime worker: both real wire shapes, context refusal and replay refusal PASS")
