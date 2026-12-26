"""Verify actual executable uses the offline provider_runtime fixture."""
import subprocess
import sys
import tempfile
from pathlib import Path

worker = str(Path(sys.argv[1]).resolve())

def call(payload, args=()):
    r = subprocess.run([worker, *args], input=payload, capture_output=True, check=True, timeout=5)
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

def config(provider="openai_compat", model="fixture-openai", enabled=True, cloud=True):
    return ("schema_version=1\n"
            f"ai_features_enabled={str(enabled).lower()}\n"
            f"cloud_calls_enabled={str(cloud).lower()}\n"
            "include_context=true\nvoice_input_enabled=false\n"
            "live_companion_enabled=false\nscreen_capture_enabled=false\n"
            "doc_capture_enabled=false\n"
            f"provider={provider}\nmodel={model}\nmax_context_chars=128\n").encode()

# Same compiled Worker executable, explicit isolated test mode. No environment
# fallback or production configuration search; no real provider or credentials.
with tempfile.TemporaryDirectory(prefix="hagemi-settings-fixture-") as root:
    path = Path(root) / "settings.cfg"
    args = ["--settings-fixture-root", root]
    def run_config(data, pinyin=b"ni"):
        if data is None:
            if path.exists():
                path.unlink()
        else:
            path.write_bytes(data)
        return call(b"SETTINGS_FIXTURE_CALLS\nS denied 1 1 private sample_private\n"
                    b"S test 5 3 public " + pinyin +
                    b"\nSETTINGS_FIXTURE_CALLS\nS replay 5 3 public ni\n", args)
    for data in [None, b"", config(enabled=False), config(cloud=False),
                 config() + b"model=fixture-openai\n", config()[:-1],
                 config().replace(b"schema_version=1", b"schema_version=2"),
                 config()+b"api_key_configured=true\n", config(model=""),
                 config(provider="mock_local"), config(model="other-model"), b"x"*4097]:
        rows = run_config(data)
        assert rows == ["0", "BLOCKED denied 1 1", "OK test 5 3 0", "0", "ERR"], rows
    rows = run_config(config())
    assert rows[:2] == ["0", "BLOCKED denied 1 1"]
    assert candidates(rows[2], "OK test 5 3 2") == ["你好呀","你好，请问"]
    assert rows[3:] == ["1","ERR"]
    rows = run_config(config("gemini_api", "models/fixture-gemini"), b"ai")
    assert candidates(rows[2], "OK test 5 3 2") == ["AI 助手","AI 输入法"]
    assert rows[3:] == ["1","ERR"]
    # A valid but different selected provider must not silently switch by pinyin.
    rows = run_config(config("gemini_api", "fixture-gemini"), b"ni")
    assert rows[2:] == ["OK test 5 3 0","1","ERR"], rows
    rows = run_config(config(), b"ai")
    assert rows[2:] == ["OK test 5 3 0","1","ERR"], rows
assert call(b"SETTINGS_FIXTURE_CALLS\n") == ["ERR"]
print("Actual isolated settings-to-Worker fixture: denied configurations made zero transport calls; explicit provider and both wire shapes PASS")
