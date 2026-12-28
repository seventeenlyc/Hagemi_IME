"""Canonical semantic fingerprints for OpenCC's experimental dictionary rebuild."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

RAW = frozenset("""
CJK_Compatibility_Ideographs STCharacters STPhrases TSCharacters TSPhrases
TWPhrases TWPhrasesRev TWVariantsPhrases TWVariants TWVariantsRevPhrases
HKVariantsPhrases HKVariants HKVariantsRevPhrases HKPhrases HKPhrasesRev
JPShinjitaiCharacters JPShinjitaiPhrases
""".split())
GENERATED = frozenset("""
TSCharactersExt STPhrases_GeneratedFromRegionalPhrases TWVariantsRev
HKVariantsRev JPShinjitaiCharactersRev
""".split())
NAMES = RAW | GENERATED
CONFIGS = frozenset("""
hk2s hk2sp hk2t jp2t s2hk s2hkp s2t s2tw s2twp t2hk t2jp t2s t2tw tw2s tw2sp tw2t
""".split())
MAX_TEXT = 32 * 1024 * 1024


def canonical(path):
    with path.open("rb") as f:
        raw = f.read(MAX_TEXT + 1)
    if len(raw) > MAX_TEXT:
        raise ValueError("dictionary text exceeds bound")
    text = raw.decode("utf-8-sig")
    entries = {}
    # Normalize only CRLF and record ordering. Value order is significant.
    for line in text.split("\n"):
        line = line.removesuffix("\r")
        if not line or line.startswith("#"):
            continue
        if line.count("\t") != 1:
            raise ValueError("invalid dictionary entry")
        key, values = line.split("\t")
        if not key or not values or any(not v for v in values.split(" ")):
            raise ValueError("empty dictionary field")
        if any(ord(c) < 32 or ord(c) == 127 for c in key+values):
            raise ValueError("control in dictionary entry")
        if key in entries:
            raise ValueError("duplicate dictionary key")
        entries[key] = values
    if not entries:
        raise ValueError("empty dictionary")
    digest = hashlib.sha256()
    for key in sorted(entries):
        digest.update((key+"\t"+entries[key]+"\n").encode("utf-8"))
    return {"entries":len(entries), "semantic_sha256":digest.hexdigest()}


def verify_generated(data, source, build, converter, scratch):
    if not converter.is_file() or not scratch.is_dir():
        raise ValueError("missing actual converter or isolated scratch")
    if {p.stem for p in data.glob("*.ocd2")} != NAMES:
        raise ValueError("unexpected dictionary names")
    evidence = {}
    for name in sorted(NAMES):
        expected = ((source/"data/dictionary") if name in RAW else (build/"data"))/(name+".txt")
        binary = data/(name+".ocd2")
        decoded = scratch/(name+".txt")
        if decoded.exists():
            raise ValueError("decode output already exists")
        subprocess.run([str(converter), "-i", str(binary), "-o", str(decoded),
                        "-f", "ocd2", "-t", "text"], cwd=converter.parent,
                       check=True, timeout=60)
        desired, actual = canonical(expected), canonical(decoded)
        if actual != desired:
            raise ValueError("dictionary semantic mismatch: "+name)
        evidence[name+".ocd2"] = actual
    return evidence


def compare(left, right, expected_git):
    if not re.fullmatch(r"(?:[0-9a-f]{40}|[0-9a-f]{64})", expected_git):
        raise ValueError("invalid expected git SHA")
    def validate(r, arch):
        if (r.get("arch") != arch or r.get("git_sha") != expected_git
            or r.get("production_release_ready") is not False
            or r.get("complete_corresponding_source_verified") is not False):
            raise ValueError("wrong report identity/scope")
        rows = r["generated_opencc_data"]
        parsed = {}
        for row in rows:
            p,s,n = row["path"],row["sha256"],row["size"]
            if (not re.fullmatch(r"[A-Za-z0-9_]+\.(?:ocd2|json)",p)
                or p in parsed or not re.fullmatch(r"[0-9a-f]{64}",s)
                or type(n) is not int or not 0<n<=MAX_TEXT):
                raise ValueError("invalid binary evidence")
            parsed[p] = (s,n)
        semantics = r["opencc_dictionary_semantics"]
        expected = {s+".ocd2" for s in NAMES}
        if set(semantics)!=expected or {p for p in parsed if p.endswith(".ocd2")}!=expected:
            raise ValueError("incomplete dictionary evidence")
        if {p for p in parsed if p.endswith(".json")} != {n+".json" for n in CONFIGS}:
            raise ValueError("incomplete configuration evidence")
        for v in semantics.values():
            if (type(v["entries"]) is not int or v["entries"]<=0
                or not re.fullmatch(r"[0-9a-f]{64}",v["semantic_sha256"])):
                raise ValueError("invalid semantic evidence")
        return parsed,semantics
    a,sa=validate(left,"x86")
    b,sb=validate(right,"x64")
    if a.keys()!=b.keys() or sa!=sb:
        raise ValueError("cross-architecture semantic or inventory mismatch")
    different = sorted(p for p in a if a[p]!=b[p])
    if any(not p.endswith(".ocd2") for p in different):
        raise ValueError("cross-architecture configuration differs")
    return {"scope":"experimental semantic comparison only", "git_sha":expected_git,
            "dictionary_semantics_equal":True, "dictionary_count":len(sa),
            "binary_data_differ":different,
            "cross_architecture_binary_loading_verified":False,
            "production_release_ready":False}


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate report JSON key")
        result[key] = value
    return result


def read_report(path):
    with path.open("rb") as f:
        raw = f.read(1024*1024+1)
    if len(raw)>1024*1024:
        raise ValueError("report too large")
    return json.loads(raw, object_pairs_hook=unique_object)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--x86",type=Path,required=True)
    p.add_argument("--x64",type=Path,required=True)
    p.add_argument("--git-sha",required=True)
    p.add_argument("--output",type=Path,required=True)
    a=p.parse_args()
    report=compare(read_report(a.x86),read_report(a.x64),a.git_sha)
    a.output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(report))


if __name__=="__main__":
    main()
