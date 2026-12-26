"""Persistent settings control child, isolated configuration and synthetic status only."""
import subprocess
import sys
import tempfile
from pathlib import Path

exe = str(Path(sys.argv[1]).resolve())
def cfg(enabled):
    return ("schema_version=1\n"
            f"ai_features_enabled={str(enabled).lower()}\n"
            f"cloud_calls_enabled={str(enabled).lower()}\n"
            "include_context=false\nvoice_input_enabled=false\nlive_companion_enabled=false\n"
            "screen_capture_enabled=false\ndoc_capture_enabled=false\n"
            "provider=openai_compat\nmodel=fixture-openai\nmax_context_chars=0\n")

def send(p, command):
    p.stdin.write((command+"\n").encode())
    p.stdin.flush()
    line=p.stdout.readline().decode().strip()
    assert line, command
    assert "synthetic-only-status-fixture" not in line
    return line.split()

def check(r, seq, instance, gen, ok):
    assert r[:2]==["SETTINGS",str(seq)],r
    assert r[2]==instance and int(r[3])==gen,r
    assert r[4:6]==(["1","0"] if ok else ["0","1"]),r
    return bytes.fromhex(r[7]).decode()

with tempfile.TemporaryDirectory(prefix="hagemi-control-") as directory:
    path=Path(directory)/"settings.cfg"
    command=[exe,"--settings-root",directory,"--synthetic-status"]
    p=subprocess.Popen(command,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    try:
        r=send(p,"SNAPSHOT 1")
        identity=r[2]; assert len(identity)==32 and int(identity,16)>=0
        assert "ai_features_enabled=false\n" in check(r,1,identity,1,False)
        assert send(p,"STATUS 2 mock_local") == ["STATUS","2",identity,"1","mock_local","not_required"]
        assert send(p,"STATUS 3 openai_compat") == ["STATUS","3",identity,"1","openai_compat","configured"]
        assert send(p,"STATUS 4 gemini_api") == ["STATUS","4",identity,"1","gemini_api","store_error"]
        path.write_text(cfg(True),encoding="utf-8",newline="\n")
        assert check(send(p,"RELOAD 5"),5,identity,2,True)==cfg(True)
        assert send(p,"RELOAD 5")==["ERR"]
        path.write_text(cfg(False),encoding="utf-8",newline="\n")
        assert check(send(p,"RELOAD 6"),6,identity,3,True)==cfg(False)
        path.write_text(cfg(True)+"api_key_configured=true\n",encoding="utf-8",newline="\n")
        assert "cloud_calls_enabled=false\n" in check(send(p,"RELOAD 7"),7,identity,4,False)
        assert send(p,"SET_CREDENTIAL 8 value")==["ERR"]
        assert send(p,"STATUS 8 "+("x"*200))==["ERR"]
        assert "cloud_calls_enabled=false\n" in check(send(p,"SNAPSHOT 8"),8,identity,4,False)
        p.stdin.close()
        assert p.wait(timeout=5)==0 and p.stderr.read()==b""
    finally:
        if p.poll() is None:p.kill()
    p2=subprocess.run([exe,"--settings-root",directory],input=b"SNAPSHOT 1\nSTATUS 2 openai_compat\n",
                      capture_output=True,check=True,timeout=5)
    rows=p2.stdout.decode().splitlines()
    new=rows[0].split()[2];assert new!=identity
    assert rows[1].split()==["STATUS","2",new,"1","openai_compat","not_configured"]
    assert not p2.stderr
    assert subprocess.run([exe],capture_output=True,timeout=5).returncode==2
print("Persistent isolated settings control: generation, restart identity, readback, fallback and status-only PASS")
