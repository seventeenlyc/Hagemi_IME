"""No real downloads, extraction of third-party archives, or package execution."""
import hashlib
import copy
import importlib.util
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPT = pathlib.Path(__file__).resolve().parents[1] / "scripts/prepare_native_dependencies.py"
sys.path.insert(0, str(SCRIPT.parent))
spec = importlib.util.spec_from_file_location("native_dep", SCRIPT)
native = importlib.util.module_from_spec(spec)
spec.loader.exec_module(native)
import verify_librime_evidence as evidence_verifier

def fixture_reviewed_lock(archives):
    lock = copy.deepcopy(evidence_verifier.load_reviewed_lock())
    lock["archives"] = {name: entry["digest"] for name, entry in archives.items()}
    return lock


def asset(name, data, algorithm="sha256", **kwargs):
    return {"name": name,
            "url": "https://github.com/rime/librime/releases/download/fixture/" + name,
            "algorithm": algorithm, "digest": hashlib.new(algorithm, data).hexdigest(),
            "size": len(data), **kwargs}


class DependencyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name)
        self.vendor = self.root / "vendor"
        self.stage = self.root / "stage"
        self.vendor.mkdir()
        self.stage.mkdir()

    def test_exact_upstream_lock_and_data_set(self):
        archives, recipes = native.load_lock()
        self.assertEqual(len(archives), 7)
        self.assertEqual(archives[native.BOOST]["digest"], "81a4d10075731966477276c47324ecd9cac02da49899d36c48eba66e40014f25")
        for arch in native.RIME_ARCHES:
            for deps in (True, False):
                item = archives[native.rime_archive_name(arch, deps)]
                self.assertEqual(item["algorithm"], "sha256")
                self.assertGreater(item["size"], 1_000_000)
                self.assertEqual(len(item["digest"]), 64)
        self.assertEqual({e["id"] for e in archives.values() if "id" in e},
                         {"Gettext.Tools", "Microsoft.Web.WebView2"})
        self.assertTrue(all(len(e["digest"]) == 128 and e["algorithm"] == "sha512"
                            for e in archives.values() if "id" in e))
        self.assertEqual([r["repo"].split("-")[-1] for r in recipes],
                         ["bopomofo", "cangjie", "essay", "pinyin", "prelude", "stroke", "pinyin"])
        files = [f["path"] for r in recipes for f in r["files"]]
        self.assertEqual(len(files), len(set(files)))
        self.assertTrue({"essay.txt", "default.yaml", "luna_pinyin.schema.yaml"} <= set(files))

    def test_bad_download_never_calls_extract(self):
        entry = asset(native.BOOST, b"good")
        def fake_run(args, **kw):
            self.assertEqual(args[0], "aria2c")
            self.assertIn("--no-conf=true", args)
            (self.stage / entry["name"]).write_bytes(b"evil")
        with patch.object(native, "run", side_effect=fake_run) as run, \
             patch.object(native, "extract_asset") as extract:
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                native.prepare(self.vendor, self.stage, "boost", {entry["name"]: entry}, [])
            run.assert_called_once()
            extract.assert_not_called()

    def test_unsupported_asset_origin_and_stale_stage(self):
        entry = asset("x.7z", b"abc")
        with patch.object(native, "run") as run:
            with self.assertRaisesRegex(ValueError, "origin"):
                native.fetch_asset({**entry, "url":"http://example.test/x.7z"}, self.stage)
            (self.stage / "x.7z").write_bytes(b"abc")
            with self.assertRaisesRegex(ValueError, "existing"):
                native.fetch_asset(entry, self.stage)
            run.assert_not_called()

    def test_extraction_rechecks_integrity(self):
        entry = asset("x.7z", b"abc")
        path = self.stage / "x.7z"
        path.write_bytes(b"abc")
        native.check_digest(path, entry)
        path.write_bytes(b"xyz")
        with patch.object(native, "run") as run:
            with self.assertRaisesRegex(ValueError, "digest mismatch"):
                native.extract_asset(path, entry, self.stage/"unpack")
            run.assert_not_called()

    def test_all_four_rime_archives_verified_before_extraction(self):
        archives = {native.rime_archive_name(arch, deps): asset(native.rime_archive_name(arch, deps), b"valid")
                    for arch in native.RIME_ARCHES for deps in (True, False)}
        calls = 0
        def fake_run(args, **kwargs):
            nonlocal calls
            self.assertEqual(args[0], "aria2c")
            calls += 1
            name = next(a.removeprefix("--out=") for a in args if a.startswith("--out="))
            (self.stage / name).write_bytes(b"valid" if calls < 4 else b"wrong")
        with patch.object(evidence_verifier, "load_reviewed_lock", return_value=fixture_reviewed_lock(archives)), \
             patch.object(native, "run", side_effect=fake_run), patch.object(native, "extract_asset") as extract:
            with self.assertRaisesRegex(ValueError,"digest mismatch"):
                native.prepare(self.vendor,self.stage,"rime",archives,[])
        self.assertEqual(calls, 4)
        extract.assert_not_called()

    def test_rime_copy_uses_separate_architectures_and_no_fallback(self):
        archives = {native.rime_archive_name(arch, deps): asset(native.rime_archive_name(arch, deps), b"archive")
                    for arch in native.RIME_ARCHES for deps in (True, False)}
        events = []
        def fake_run(args, **kwargs):
            if args[0] == "aria2c":
                name = next(a.removeprefix("--out=") for a in args if a.startswith("--out="))
                (self.stage / name).write_bytes(b"archive")
                events.append("download")
            else:
                self.assertEqual(args[0],"7z")
                self.assertEqual(events[:4], ["download"]*4)
                archive = pathlib.Path(args[2]).name
                dst = pathlib.Path(args[3].removeprefix("-o"))
                arch = "x64" if "-x64.7z" in archive else "x86"
                if archive.startswith("rime-deps-"):
                    target=dst/"share"/"opencc"
                    target.mkdir(parents=True)
                    (target/"TSCharacters.ocd2").write_bytes(arch.encode())
                else:
                    lib=dst/"dist"/"lib"
                    lib.mkdir(parents=True)
                    for f in ("rime.lib","rime.dll"):
                        (lib/f).write_bytes(arch.encode())
                    include=dst/"dist"/"include"
                    include.mkdir()
                    (include/"rime_api.h").write_bytes(b"header")
                from verify_librime_evidence import ROOT as evidence_root, load_reviewed_lock
                kind = "deps" if archive.startswith("rime-deps-") else "core"
                for evidence in load_reviewed_lock()["archive_members"]:
                    if evidence["architecture"] == arch and evidence["archive_kind"] == kind:
                        path = dst / evidence["member"]
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes((evidence_root / evidence["repo_evidence"]).read_bytes())
                events.append(archive)
        with patch.object(evidence_verifier, "load_reviewed_lock", return_value=fixture_reviewed_lock(archives)), \
             patch.object(native,"run",side_effect=fake_run):
            native.prepare(self.vendor,self.stage,"rime",archives,[])
        self.assertEqual((self.vendor/"output/Win32/rime.dll").read_bytes(),b"x86")
        self.assertEqual((self.vendor/"output/rime.dll").read_bytes(),b"x64")
        self.assertEqual((self.vendor/"output/data/opencc/TSCharacters.ocd2").read_bytes(),b"x64")
        self.assertEqual((self.vendor/"include/rime_api.h").read_bytes(),b"header")

    def test_rime_pin_mismatch_stops_before_download_or_extract(self):
        archives, _ = native.load_lock()
        name = native.rime_archive_name("x64", True)
        archives[name] = {**archives[name], "digest": "f" * 64}
        with patch.object(native, "fetch_asset") as fetch, \
             patch.object(native, "extract_asset") as extract, \
             patch.object(native, "publish_file") as publish:
            with self.assertRaisesRegex(ValueError, "archive pin changed"):
                native.prepare(self.vendor, self.stage, "rime", archives, [])
            with self.assertRaisesRegex(ValueError, "archive pin changed"):
                native.install_rime(self.vendor, self.stage, archives, {})
            fetch.assert_not_called()
            extract.assert_not_called()
            publish.assert_not_called()

    def test_rime_evidence_mismatch_stops_before_publication(self):
        from verify_librime_evidence import ROOT as evidence_root, load_reviewed_lock
        names, _ = native.load_lock()
        paths = {name: self.stage / name for name in names}
        sentinel = self.vendor / "existing"
        sentinel.write_bytes(b"unchanged")
        def extract(archive, entry, destination):
            arch = "x64" if "-x64.7z" in archive.name else "x86"
            kind = "deps" if archive.name.startswith("rime-deps-") else "core"
            if kind == "core":
                lib = destination / "dist" / "lib"
                lib.mkdir(parents=True)
                for name in ("rime.dll", "rime.lib"):
                    (lib / name).write_bytes(arch.encode())
                include = destination / "dist" / "include"
                include.mkdir()
                (include / "rime_api.h").write_bytes(b"header")
            else:
                target = destination / "share" / "opencc"
                target.mkdir(parents=True)
                (target / "TSCharacters.ocd2").write_bytes(arch.encode())
            for evidence in load_reviewed_lock()["archive_members"]:
                if evidence["architecture"] == arch and evidence["archive_kind"] == kind:
                    p = destination / evidence["member"]
                    p.parent.mkdir(parents=True, exist_ok=True)
                    data = (evidence_root / evidence["repo_evidence"]).read_bytes()
                    if evidence["member"].endswith("yaml-cpp-config-version.cmake"):
                        data = b"X" + data[1:]
                    p.write_bytes(data)
        with patch.object(native, "extract_asset", side_effect=extract), \
             patch.object(native, "publish_file") as publish:
            with self.assertRaisesRegex(ValueError, "source evidence digest mismatch"):
                native.install_rime(self.vendor, self.stage, names, paths)
            publish.assert_not_called()
        self.assertEqual(list(self.vendor.iterdir()), [sentinel])
        self.assertEqual(sentinel.read_bytes(), b"unchanged")

    def test_nuget_only_uses_verified_local_feed_and_rechecks_restored_bytes(self):
        entries = [asset("gettext.tools.0.23.1.nupkg",b"gettext",algorithm="sha512",id="Gettext.Tools",version="0.23.1"),
                   asset("microsoft.web.webview2.1.0.3124.44.nupkg",b"webview",algorithm="sha512",id="Microsoft.Web.WebView2",version="1.0.3124.44")]
        source = self.vendor / "winsparkle"
        source.mkdir()
        (source/"packages.config").write_text('<packages><package id="Gettext.Tools" version="0.23.1"/><package id="Microsoft.Web.WebView2" version="1.0.3124.44"/></packages>')
        def fake_run(args, *, cwd=None, **kwargs):
            feed = self.stage/"nuget-feed"
            if args[0]=="aria2c":
                name=next(a.removeprefix("--out=") for a in args if a.startswith("--out="))
                (feed/name).write_bytes(b"gettext" if name.startswith("gettext") else b"webview")
            else:
                self.assertEqual(args[0:2],["nuget","restore"])
                self.assertEqual(args[args.index("-Source")+1],str(feed))
                self.assertIn("-NoHttpCache",args)
                self.assertIn("-PackageSaveMode",args)
                self.assertIn("-DirectDownload",args)
                self.assertTrue(all((feed/e["name"]).exists() for e in entries))
                for entry in entries:
                    folder=source/"packages"/(entry["id"]+"."+entry["version"])
                    folder.mkdir(parents=True)
                    shutil.copyfile(feed/entry["name"],folder/entry["name"])
                    if entry["id"]=="Microsoft.Web.WebView2":
                        (folder/entry["name"]).write_bytes(b"webviex")
        with patch.object(native,"run",side_effect=fake_run):
            with self.assertRaisesRegex(ValueError,"digest mismatch"):
                native.restore_winsparkle(self.vendor,self.stage,{e["name"]:e for e in entries})

    def test_install_data_projects_actual_pinned_default_before_publish(self):
        _, recipes = native.load_lock()
        raw = (SCRIPT.parents[1] / "tests/fixtures/rime-prelude-f841557-default.yaml").read_bytes()
        output = self.vendor / "output"
        (output / "data").mkdir(parents=True)
        (self.vendor / "LICENSE.txt").write_bytes(b"license fixture")
        (self.vendor / "README.md").write_bytes(b"readme fixture")
        def collect(recipe, stage, target):
            for item in recipe["files"]:
                name = item["path"]
                (target / name).write_bytes(raw if name == "default.yaml" else b"fixture")
        with patch.object(native, "collect_recipe", side_effect=collect):
            native.install_data(self.vendor, self.stage, recipes)
        actual = (output / "data/default.yaml").read_bytes()
        self.assertEqual(actual, raw.replace(b"  - schema: quick5\n", b"", 1))
        self.assertEqual(hashlib.sha256(actual).hexdigest(), native.DEFAULT_SCHEMA_PROJECTION["output_sha256"])

    def test_recipe_git_pin_actual_local_repository(self):
        # Real Git operations against an isolated synthetic repository; only
        # the fetch URL is redirected, never access real external data.
        repo=self.root/"source"
        repo.mkdir()
        subprocess.run(["git","init","--object-format=sha1","-q",str(repo)],check=True)
        (repo/"default.yaml").write_bytes(b"schema_list: []\n")
        prefix=["git","-C",str(repo)]
        subprocess.run(prefix+["add","default.yaml"],check=True)
        subprocess.run(prefix+["-c","user.email=fixture@example.invalid","-c","user.name=Fixture","-c","commit.gpgsign=false","commit","-qm","fixture"],check=True)
        commit=subprocess.check_output(prefix+["rev-parse","HEAD"],text=True).strip()
        blob=subprocess.check_output(prefix+["rev-parse","HEAD:default.yaml"],text=True).strip()
        recipe={"repo":"rime/rime-prelude","commit":commit,"files":[{"path":"default.yaml","blob":blob,"size":16}]}
        data=self.stage/"data"
        data.mkdir()
        original_run=native.run
        def local_run(args, **kwargs):
            args=list(args)
            if "fetch" in args:
                i=args.index("https://github.com/rime/rime-prelude.git")
                args[i]=str(repo)
            return original_run(args,**kwargs)
        with patch.object(native,"run",side_effect=local_run):
            native.collect_recipe(recipe,self.stage,data)
        self.assertEqual((data/"default.yaml").read_bytes(),b"schema_list: []\n")


if __name__ == "__main__":
    unittest.main()
