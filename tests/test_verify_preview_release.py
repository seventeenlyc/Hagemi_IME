import hashlib
import json
import pathlib
import sys
import subprocess
import shutil
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "scripts"))
import verify_preview_release as v


class VerifyReleaseTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.directory = pathlib.Path(self.temp.name)
        self.commit = "a" * 64
        binary = f"HagemiIME-preview-{self.commit[:12]}-windows-x86-x64.zip"
        source = f"HagemiIME-source-{self.commit[:12]}.zip"
        for name, data in ((binary,b"binary"),(source,b"source")):
            (self.directory / name).write_bytes(data)
        subprocess.run([sys.executable, str(pathlib.Path(v.__file__)), "--directory",
                        str(self.directory), "--commit", self.commit, "--write-checksums"], check=True)
        self.expected = v.expected_assets(self.directory,self.commit)
        self.asset = {"name":binary,"size":6,"digest":"sha256:"+hashlib.sha256(b"binary").hexdigest(),"state":"uploaded"}
        self.release={"tag_name":"hagemi-preview-"+self.commit,"draft":True,"prerelease":True,
                      "target_commitish":self.commit,"assets":[self.asset]}

    def tearDown(self): self.temp.cleanup()

    def test_absence_vs_partial_vs_complete(self):
        self.assertEqual(v.verify_releases([[]],self.commit,self.expected),["CREATE",*self.expected])
        self.assertEqual(v.verify_releases([[],[self.release]],self.commit,self.expected),
                         ["EXISTING",*[k for k in self.expected if k!=self.asset["name"]]])
        self.release["assets"]=[{"name":k,"size":size,"digest":f"sha256:{digest}","state":"uploaded"}
                                for k,(size,digest) in self.expected.items()]
        self.assertEqual(v.verify_releases([[self.release]],self.commit,self.expected),["EXISTING"])

    def test_same_size_different_sha_rejected(self):
        self.asset["digest"]="sha256:"+"f"*64
        with self.assertRaisesRegex(ValueError,"digest"):v.verify_releases([[self.release]],self.commit,self.expected)

    def test_unavailable_digest_or_incomplete_upload(self):
        for field,value in (("digest",None),("state","starter")):
            with self.subTest(field=field):
                changed={**self.release,"assets":[{**self.asset,field:value}]}
                with self.assertRaises(ValueError):v.verify_releases([[changed]],self.commit,self.expected)

    def test_empty_starter_explains_how_to_resume_only_for_a_draft(self):
        name = self.asset["name"]
        starter = {"name": name, "size": 0, "state": "starter", "digest": None}
        source = v.bundle_names(self.commit)[1]
        size, digest = self.expected[source]
        uploaded = {"name": source, "size": size, "state": "uploaded", "digest": f"sha256:{digest}"}
        self.release["assets"] = [starter, uploaded]
        with self.assertRaisesRegex(ValueError, "empty starter.*Re-run failed jobs") as error:
            v.verify_releases([[self.release]], self.commit, self.expected)
        self.assertIn(name, str(error.exception))

        with self.assertRaisesRegex(ValueError, "unpublished preview"):
            v.verify_releases([[{**self.release, "draft": False}]], self.commit, self.expected)
        for changed in ({**starter, "size": 1}, {**starter, "name": "unexpected.zip"}):
            with self.subTest(asset=changed), self.assertRaises(ValueError) as error:
                v.verify_releases([[{**self.release, "assets": [changed]}]], self.commit, self.expected)
            self.assertNotIn("Re-run failed jobs", str(error.exception))

        # After a maintainer removes the empty placeholder, the original
        # artifact can be used to fill only the missing upload.
        self.release["assets"] = [uploaded]
        self.assertEqual(v.verify_releases([[self.release]], self.commit, self.expected),
                         ["EXISTING", name, "SHA256SUMS.txt"])

    def test_release_plan_checks_the_actual_remote_tag_before_create_or_resume(self):
        remote = self.directory / "remote"
        subprocess.run(["git", "init", "--quiet", "--object-format=sha256", str(remote)], check=True)

        def git(*args):
            return subprocess.check_output(
                ["git", "-C", str(remote), "-c", "user.name=Preview Test",
                 "-c", "user.email=preview@example.invalid", *args], text=True).strip()

        git("commit", "--quiet", "--allow-empty", "--no-gpg-sign", "-m", "fixture")
        local_commit = git("rev-parse", "HEAD")
        tag = f"hagemi-preview-{self.commit}"
        releases = self.directory / "releases.json"
        def plan(pages, commit=self.commit, remote_path=remote, *options):
            releases.write_text(json.dumps(pages), encoding="utf-8")
            return subprocess.run(
                [sys.executable, v.__file__, "--directory", str(self.directory), "--commit", commit,
                 "--releases", str(releases), "--git-remote", str(remote_path), *options],
                text=True, capture_output=True,
            )

        absent = plan([[]])
        self.assertEqual(absent.returncode, 0, absent.stderr)
        self.assertEqual(absent.stdout.splitlines()[0], "CREATE")
        draft_without_tag = plan([[self.release]])
        self.assertEqual(draft_without_tag.returncode, 0, draft_without_tag.stderr)
        self.assertEqual(draft_without_tag.stdout.splitlines()[0], "EXISTING")

        git("tag", "--no-sign", tag)
        for pages in ([[]], [[self.release]]):
            with self.subTest(pages=pages):
                rejected = plan(pages)
                self.assertEqual(rejected.returncode, 2, rejected.stderr)
                self.assertIn("Remote preview tag points to a different commit", rejected.stderr)
                self.assertEqual(rejected.stdout, "")

        for name in v.bundle_names(local_commit):
            (self.directory / name).write_bytes(b"new bundle")
        (self.directory / "SHA256SUMS.txt").unlink()
        v.write_checksums(self.directory, local_commit)
        git("tag", "--annotate", "--no-sign", "-m", "approved", f"hagemi-preview-{local_commit}")
        complete = {
            **self.release, "tag_name": f"hagemi-preview-{local_commit}", "target_commitish": local_commit,
            "assets": [
                {"name": name, "size": size, "digest": f"sha256:{digest}", "state": "uploaded"}
                for name, (size, digest) in v.expected_assets(self.directory, local_commit).items()
            ],
        }
        accepted = plan([[complete]], local_commit, remote, "--require-complete")
        self.assertEqual(accepted.returncode, 0, accepted.stderr)
        self.assertEqual(accepted.stdout.splitlines(), ["EXISTING"])
        unreachable = plan([[]], local_commit, remote / "missing")
        self.assertEqual(unreachable.returncode, 2)
        self.assertIn("Could not read the remote preview tag", unreachable.stderr)

    def test_wrong_target_public_release_or_duplicate_asset(self):
        for release in ({**self.release,"draft":False},{**self.release,"target_commitish":"b"*64},
                        {**self.release,"assets":[self.asset,self.asset]},
                        {**self.release,"assets":[{**self.asset,"name":"unexpected"}]}):
            with self.assertRaises(ValueError):v.verify_releases([[release]],self.commit,self.expected)

    def test_invalid_releases_response_and_ambiguous_tag(self):
        for pages in ([], {}, [[{}]], [[self.release],[self.release]]):
            with self.assertRaises(ValueError):v.verify_releases(pages,self.commit,self.expected)

    def test_generated_manifest_is_canonical_and_sha256sum_compatible(self):
        m = self.directory / "SHA256SUMS.txt"
        expectation = "".join(f"{v.sha256(self.directory / n)}  {n}\n" for n in v.bundle_names(self.commit)).encode("ascii")
        self.assertEqual(m.read_bytes(), expectation)
        with self.assertRaises(FileExistsError):
            v.write_checksums(self.directory, self.commit)
        self.assertEqual(m.read_bytes(), expectation)
        checksum = shutil.which("sha256sum")
        self.assertIsNotNone(checksum, "CI must provide sha256sum")
        subprocess.run([checksum, "-c", m.name], cwd=self.directory, check=True)
        m.write_bytes(expectation.replace(b"  ", b" *"))
        with self.assertRaisesRegex(ValueError, "checksum"):
            v.expected_assets(self.directory, self.commit)

    def test_manifest_mismatch_does_not_authorize_upload(self):
        (self.directory / self.asset["name"]).write_bytes(b"mutate")
        with self.assertRaisesRegex(ValueError,"checksum"):v.expected_assets(self.directory,self.commit)


if __name__=="__main__":unittest.main()
