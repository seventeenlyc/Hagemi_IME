"""Synthetic orchestration tests; actual runtime evidence uses hosted ZIP CI."""
import hashlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import prepare_first_run_payload as first
import build_real_nsis_payload as payload
import generate_generation_manifest as ggm

def run_git(root, *args):
    return subprocess.run(["git", "-C", str(root), *args], check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout

class CandidateTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        run_git(self.repo, "init", "--object-format=sha256")
        run_git(self.repo, "config", "core.autocrlf", "false")
        run_git(self.repo, "config", "user.name", "Fixture")
        run_git(self.repo, "config", "user.email", "fixture@example.invalid")
        scripts = self.repo / "scripts"
        scripts.mkdir()
        for index, name in enumerate(first.MODULES):
            (scripts / name).write_bytes(f"# synthetic {index}\n".encode())
        # An unrelated test script must never enter the candidate.
        (scripts / "test_unsafe_example.ps1").write_bytes(b"# test-only\n")
        run_git(self.repo, "add", ".")
        run_git(self.repo, "commit", "-m", "fixture")
        self.commit = run_git(self.repo, "rev-parse", "HEAD").strip().decode()
        self.zip = self.root / "runtime.zip"
        self.zip.write_bytes(b"synthetic only, not an actual ZIP")
        self.zip_sha = first.digest(self.zip.read_bytes())
        self.dest = self.root / "candidate"
        self.records = []
        paths = ["x64/weaselx64.dll", "x86/weasel.dll"] + [
            f"x64/test{i}.exe" for i in range(9)] + [
            f"x64/data/data{i}.yaml" for i in range(68)] + [
            f"licenses/license{i}.txt" for i in range(6)]
        self.files = {path: ("synthetic:"+path).encode() for path in paths}
        self.records = [{"target_path": path,"size_bytes":len(data),
                         "sha256": hashlib.sha256(data).hexdigest()}
                        for path,data in self.files.items()]
    def fake_stage(self, **kwargs):
        self.assertEqual(kwargs["commit"], self.commit)
        self.assertEqual(kwargs["expected_zip_sha256"], self.zip_sha)
        self.assertEqual(kwargs["repo_root"], self.repo)
        self.assertEqual(kwargs["mode"], "preview-only")
        root = kwargs["staging_dir"]
        root.mkdir()
        for name,data in self.files.items():
            out = root / name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(data)
        manifest = payload.serialize(self.records)
        (root / ggm.MANIFEST).write_bytes(manifest)
        return {"status":"pass","scope":"preview_physical_staging_audit_only",
                "commit":self.commit,"input_zip_sha256":self.zip_sha,
                "asset_count":85,"production_release_ready":False,
                "manifest_sha256":first.digest(manifest)}
    def invoke(self):
        return first.prepare_first_run_payload(self.zip,self.zip_sha,self.commit,
                                               self.repo,self.dest)
    def test_candidate_exact_89_and_pinned_modules(self):
        with patch.object(first.pig, "prepare_staging", side_effect=self.fake_stage):
            result = self.invoke()
        raw, rows = payload.read_manifest(self.dest, result["registered_candidate_manifest_sha256"])
        self.assertEqual(len(rows),89)
        self.assertEqual(result["runtime_asset_count"],85)
        self.assertFalse(result["first_run_entry_installed"])
        self.assertFalse(result["public_release_allowed"])
        self.assertEqual({p["target_path"] for p in rows if "first_run/" in p["target_path"]},
                         {"x64/first_run/"+name for name in first.MODULES})
        self.assertTrue((self.dest / "x64/HagemiIMEx64.dll").is_file())
        self.assertFalse((self.dest / "x64/weaselx64.dll").exists())
        self.assertEqual(first.digest(raw),result["registered_candidate_manifest_sha256"])
    def test_dirty_module_refused_before_stage(self):
        (self.repo / "scripts" / first.MODULES[0]).write_bytes(b"modified")
        with patch.object(first.pig,"prepare_staging") as mock:
            with self.assertRaises(Exception): self.invoke()
            mock.assert_not_called()
        self.assertFalse(self.dest.exists())
    def test_independent_module_checkout_same_commit(self):
        other=self.root/"modules"
        run_git(self.repo, "clone", "--no-checkout", "--no-hardlinks", str(self.repo), str(other))
        run_git(other, "config", "core.autocrlf", "false")
        run_git(other, "checkout", "--detach", self.commit)
        # Runtime source worktree may have checkout-specific newline bytes.
        # The module source is independently verified as exact canonical blob bytes.
        (self.repo/"scripts"/first.MODULES[0]).write_bytes(b"# checkout bytes\r\n")
        with patch.object(first.pig, "prepare_staging", side_effect=self.fake_stage):
            result=first.prepare_first_run_payload(self.zip,self.zip_sha,self.commit,
                         self.repo,self.dest,module_repo=other)
        self.assertEqual(result["asset_count"],89)
        self.assertEqual((self.dest/"x64/first_run"/first.MODULES[0]).read_bytes(),
                         (other/"scripts"/first.MODULES[0]).read_bytes())
    def test_wrong_commit_refused_before_stage(self):
        with patch.object(first.pig,"prepare_staging") as mock:
            with self.assertRaises(Exception):
                first.prepare_first_run_payload(self.zip,self.zip_sha,"a"*64,self.repo,self.dest)
            mock.assert_not_called()
    def test_wrong_report_commit_refused(self):
        def wrong(**kw):
            report = self.fake_stage(**kw)
            report["commit"]="b"*64
            return report
        with patch.object(first.pig,"prepare_staging",side_effect=wrong):
            with self.assertRaises(ValueError): self.invoke()
        self.assertFalse(self.dest.exists())
    def test_wrong_report_zip_digest_refused(self):
        def wrong(**kw):
            report = self.fake_stage(**kw)
            report["input_zip_sha256"]="c"*64
            return report
        with patch.object(first.pig,"prepare_staging",side_effect=wrong):
            with self.assertRaises(ValueError): self.invoke()
        self.assertFalse(self.dest.exists())
    def test_missing_committed_module_refused(self):
        (self.repo / "scripts" / first.MODULES[0]).unlink()
        run_git(self.repo, "add", "-u")
        run_git(self.repo, "commit", "-m", "missing module")
        self.commit = run_git(self.repo, "rev-parse", "HEAD").strip().decode()
        with patch.object(first.pig,"prepare_staging") as mock:
            with self.assertRaises(ValueError): self.invoke()
            mock.assert_not_called()
    def test_stage_tamper_refused(self):
        def tamper(**kw):
            report = self.fake_stage(**kw)
            (kw["staging_dir"] / "x64/weaselx64.dll").write_bytes(b"bad")
            return report
        with patch.object(first.pig,"prepare_staging",side_effect=tamper):
            with self.assertRaises(Exception): self.invoke()
        self.assertFalse(self.dest.exists())
    def test_output_existing_not_overwritten(self):
        self.dest.mkdir()
        marker=self.dest/"marker"
        marker.write_bytes(b"preserve")
        with patch.object(first.pig,"prepare_staging") as mock:
            with self.assertRaises(ValueError): self.invoke()
            mock.assert_not_called()
        self.assertEqual(marker.read_bytes(),b"preserve")

if __name__ == "__main__":
    unittest.main(verbosity=2)
