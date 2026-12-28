import hashlib
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"scripts"))
import generate_generation_manifest as gen

def report(paths):
    records=[{"target_path":p,"size_bytes":5,"sha256":hashlib.sha256(b"hello").hexdigest()} for p in paths]
    return {"status":"pass","finding_count":0,"findings":[],"asset_count":len(records),"records":records}

class GenerationExport(unittest.TestCase):
    def test_native_fixture_bytes(self):
        data=gen.render(report(["bin/sample.bin"]))
        self.assertEqual(hashlib.sha256(data).hexdigest(),"38f95bd7506a31dc6dd4d0dc9decacc8346129550752b500b0f855132112720c")
    def test_canonical_order(self):
        self.assertEqual(gen.render(report(["z","Bin/a"])),gen.render(report(["Bin/a","z"])))
    def test_paths(self):
        for paths in [["a","A"],["A/file","a/other"],["a","a/b"],["a/b","a"],["generation.manifest"],["GENERATION.MANIFEST/x"],["../a"],["a//b"],["x:stream"],["NUL.txt"],["a "],["a."]]:
            with self.subTest(paths=paths),self.assertRaises(ValueError):
                gen.render(report(paths))
    def test_invalid_report(self):
        for key,value in [("status","fail"),("finding_count",False),("asset_count",2),("findings",["error"])]:
            r=report(["bin/a"]);r[key]=value
            with self.assertRaises(ValueError):gen.render(r)
        for size in [0,True,-1,1024**3+1]:
            r=report(["a"]);r["records"][0]["size_bytes"]=size
            with self.assertRaises(ValueError):gen.render(r)
        with self.assertRaises(ValueError):gen.unique([("records",[]),("records",[])])
if __name__=="__main__":
    unittest.main()
