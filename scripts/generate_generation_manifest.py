#!/usr/bin/env python3
"""Turn passed installer staging report into the strict native generation manifest.

This serializes audited expected bytes; it does not authenticate the report,
verify a signature, produce an installer, or re-open staged assets. The trusted
build/release system must bind the resulting SHA-256 to the intended release.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

HEADER = b"HAGEMI-GENERATION-1\n"
MANIFEST = "generation.manifest"
MAX_BYTES = 1024**3
MAX_ENTRIES = 4096
MAX_MEMBERS = 8192
MAX_MANIFEST = 4*1024**2

def unique(pairs):
    out = {}
    for k,v in pairs:
        if k in out:
            raise ValueError("duplicate report member")
        out[k]=v
    return out

def valid(path):
    if not isinstance(path,str) or len(path)>240 or not path:
        return False
    for part in path.split("/"):
        if not re.fullmatch(r"[A-Za-z0-9_.-]+",part) or part.endswith("."):
            return False
        stem=part.split(".",1)[0].lower()
        if stem in {"con","prn","aux","nul"} or re.fullmatch(r"(com|lpt)[0-9]",stem):
            return False
    return True

def render(report):
    if not isinstance(report,dict) or report.get("status")!="pass" or type(report.get("finding_count")) is not int or report["finding_count"]!=0 or report.get("findings")!=[]:
        raise ValueError("not a passed staging report")
    records=report.get("records")
    if not isinstance(records,list) or not 1<=len(records)<=MAX_ENTRIES or type(report.get("asset_count")) is not int or report["asset_count"]!=len(records):
        raise ValueError("invalid staging record count")
    members={MANIFEST:(MANIFEST,False)}
    ordered={}
    total=0
    for rec in records:
        if not isinstance(rec,dict):
            raise ValueError("invalid record")
        path,sha,size=rec.get("target_path"),rec.get("sha256"),rec.get("size_bytes")
        if not valid(path) or not isinstance(sha,str) or not re.fullmatch(r"[0-9a-f]{64}",sha) or type(size) is not int or not 0<size<=MAX_BYTES-total:
            raise ValueError("invalid path/digest/size")
        total+=size
        key=path.lower()
        if key in members:
            raise ValueError("duplicate or conflicting file")
        members[key]=(path,False)
        parts=path.split("/")
        for i in range(1,len(parts)):
            d="/".join(parts[:i])
            item=(d,True)
            if members.setdefault(d.lower(),item)!=item:
                raise ValueError("directory case/type conflict")
        if len(members)>MAX_MEMBERS:
            raise ValueError("inventory exceeds member bound")
        ordered[key]=f"{sha}\t{size}\t{path}\n".encode("ascii")
    data=HEADER+b"".join(ordered[k] for k in sorted(ordered))
    if len(data)>MAX_MANIFEST:
        raise ValueError("manifest exceeds bound")
    return data

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("report",type=Path)
    p.add_argument("output",type=Path)
    a=p.parse_args()
    with a.report.open("rb") as f:
        raw=f.read(4*1024**2+1)
    if len(raw)>4*1024**2:
        raise ValueError("report exceeds bound")
    data=render(json.loads(raw,object_pairs_hook=unique,parse_constant=lambda _: (_ for _ in ()).throw(ValueError("invalid constant"))))
    if a.output.name!=MANIFEST:
        raise ValueError("output must be named generation.manifest")
    with a.output.open("xb") as f:
        f.write(data)
    print(json.dumps({"scope":"staging manifest bytes only","manifest_sha256":hashlib.sha256(data).hexdigest(),"bytes":len(data),"production_release_ready":False}))

if __name__=="__main__":
    main()
