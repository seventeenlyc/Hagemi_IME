"""Pure gate and workflow contract tests; no release calls."""
import unittest
from pathlib import Path
import sys
import re
import json
from unittest.mock import patch
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"scripts"))
import prepare_curated_launcher_payload as curated
import generate_embedded_setup as embedded
import stage_curated_native_payload as native
import build_real_nsis_payload as payload
from test_embedded_payload_profile import build_records
from prepare_curated_launcher_payload import owner_retention_dispatch
from verify_curated_owner_retention import NAMES, TRUE, FALSE, verify

class Retention(unittest.TestCase):
    def test_exact_owner_dispatch(self):
        digest="1"*64
        env=dict(GITHUB_EVENT_NAME="workflow_dispatch", GITHUB_REF="refs/heads/main",
                 GITHUB_WORKFLOW_REF="seventeenlyc/Hagemi_IME/.github/workflows/retain_curated_owner_trial.yml@refs/heads/main",
                 GITHUB_REPOSITORY="seventeenlyc/Hagemi_IME", GITHUB_ACTOR="seventeenlyc",
                 GITHUB_TRIGGERING_ACTOR="seventeenlyc", GITHUB_ACTOR_ID="233707199",
                 OWNER_PRIVATE_DRAFT="true", GITHUB_SHA=digest, OWNER_EXPECTED_MAIN=digest)
        self.assertTrue(owner_retention_dispatch(env))
        for key in env:
            bad=dict(env);bad[key]="wrong"
            self.assertFalse(owner_retention_dispatch(bad),key)
            del bad[key]
            self.assertFalse(owner_retention_dispatch(bad),key)

    def test_same_run_acceptance_steps(self):
        original=(ROOT/".github/workflows/curated-owner-trial.yml").read_text()
        retained=(ROOT/".github/workflows/retain_curated_owner_trial.yml").read_text()
        start="      - name: Checkout exact review"
        self.assertEqual(original[original.index(start):original.index("      - uses: actions/upload-artifact@")],
                         retained[retained.index(start):retained.index("      - name: Retain same-run")])
        header=retained[:retained.index(start)]
        for token in ("workflow_dispatch:", "owner_private_draft:", "default: false", "expected_main:",
                      "github.ref == 'refs/heads/main'", "github.actor == 'seventeenlyc'",
                      "github.actor_id == '233707199'", "github.triggering_actor == 'seventeenlyc'",
                      "inputs.owner_private_draft == true", "inputs.expected_main == github.sha",
                      "group: hagemi-owner-launcher-retention", "cancel-in-progress: false"):
            self.assertIn(token, header)
        self.assertNotIn("  push:",header)
        self.assertNotIn("  pull_request:",header)
        self.assertNotIn("upload-artifact",retained)
        self.assertTrue(retained.rstrip().endswith("& ./scripts/retain_curated_owner_trial.ps1"))

    def test_bound_evidence_and_negative_controls(self):
        a=build_records(embedded.LAUNCHER_EXTRAS)
        row=next(r for r in a if r["target_path"]=="x64/data/static0.yaml")
        row.update(target_path=curated.SCHEMA,size_bytes=curated.ORIGINAL_SCHEMA[0],sha256=curated.ORIGINAL_SCHEMA[1])
        assets=[]
        for r in a:
            p=r["target_path"]
            if p.startswith("x64/data/"):
                size,sha=curated.NEW_SCHEMA if p==curated.SCHEMA else (r["size_bytes"],r["sha256"])
                assets.append(dict(source=p[4:],size=size,sha256=sha))
        assets.append(dict(source=curated.PACK[4:],size=curated.NEW_PACK[0],sha256=curated.NEW_PACK[1]))
        proj=dict(assets=assets)
        b=curated.plan(a,proj)
        info=dict(target_path=native.LAUNCHER,size_bytes=888,sha256="4"*64)
        c=native.replace_launcher(b,info)
        raw=dict(zip(("generation.manifest","curated-generation.manifest","native-generation.manifest"),
                     map(payload.serialize,(a,b,c))))
        raw["reviewed-projection.json"]=b"synthetic-fixture"
        H=lambda k:payload.digest(raw[k])
        def put(key, **fields):raw[key]=json.dumps(fields,sort_keys=True).encode()
        false=dict(first_run_executed=False,installer_executed=False,production_release_ready=False,public_release_allowed=False)
        put("staging.json",commit=curated.RUNTIME_COMMIT,runtime_zip_sha256=curated.RUNTIME_ZIP,
            asset_count=91,runtime_asset_count=85,scope="first_run_launcher_candidate_staging_only",
            candidate_manifest_sha256=H("generation.manifest"),**false)
        commit,setup,probe="1"*64,"2"*64,"3"*64
        put("curated-staging.json",baseline_manifest_sha256=H("generation.manifest"),baseline_report_sha256=H("staging.json"),
            candidate_manifest_sha256=H("curated-generation.manifest"),review_commit=commit,
            runtime_source_commit=curated.RUNTIME_COMMIT, runtime_zip_sha256=curated.RUNTIME_ZIP,
            projection_sha256=curated.PROJECTION_SHA, projection_review_commit=curated.PROJECTION_REVIEW,
            scope="hosted_curated_launcher_payload_staging_only",data_count=69,asset_count=92,
            unchanged_member_count=90,installer_created=False,**false)
        sources=[{"synthetic":True}]
        put("native-staging.json",scope="hosted_curated_native_payload",review_commit=commit,
            base_manifest_sha256=H("curated-generation.manifest"),base_staging_sha256=H("curated-staging.json"),
            runtime_source_commit=curated.RUNTIME_COMMIT,projection_sha256=curated.PROJECTION_SHA,
            member_count=92,unchanged_from_92=91,launcher=info,launcher_sources=sources,
            manifest_sha256=H("native-generation.manifest"),installer_created=False,production_release_ready=False,public_release_allowed=False)
        put("native-build.json",setup_sha256=setup,probe_sha256=probe,
            launcher_sha256=info["sha256"],manifest_sha256=H("native-generation.manifest"))
        put("native-closure.json",scope="hosted_curated_owner_trial_acceptance",review_commit=commit,
            member_count=92,manifest_sha256=H("native-generation.manifest"),setup_sha256=setup,
            **{k:True for k in TRUE},**{k:False for k in FALSE})
        args=(commit,setup,probe,info,sources)
        with patch.object(curated,"projection_from_bytes",return_value=proj):
            self.assertEqual(verify(raw,*args),H("native-generation.manifest"))
            for k in TRUE+FALSE+("member_count","setup_sha256","review_commit"):
                bad=dict(raw);d=json.loads(bad["native-closure.json"])
                d[k]=not d[k] if isinstance(d[k],bool) else "wrong"
                bad["native-closure.json"]=json.dumps(d).encode()
                with self.assertRaises(ValueError,msg=k):verify(bad,*args)
            for k in ("generation.manifest","curated-generation.manifest","native-generation.manifest",
                      "staging.json","curated-staging.json","native-staging.json","native-build.json"):
                bad=dict(raw);bad[k]+=b"\n"
                if k in ("native-staging.json","native-build.json"):
                    # Whitespace-only JSON changes in final records have no semantic impact; mutate a bound field instead.
                    d=json.loads(bad[k]);d["manifest_sha256"]="0"*64;bad[k]=json.dumps(d).encode()
                with self.assertRaises(ValueError,msg=k):verify(bad,*args)

    def test_release_is_create_only(self):
        script=(ROOT/"scripts/retain_curated_owner_trial.ps1").read_text()
        commands=[line.strip() for line in script.splitlines() if line.strip().startswith("gh release ")]
        self.assertEqual(len(commands),1)
        self.assertIn("gh release create",commands[0])
        self.assertIn("--draft --prerelease",commands[0])
        for k in ("Test-CuratedOwnerRetentionDispatch","Require-Main","Read-MatchingReleases",
                  "git diff --name-only --no-renames","verify_curated_owner_retention.py",
                  "Assert-OwnerTrialBinaryBinding","$asset.digest -cne $hashes[$name].digest",
                  "$release.tag_name -cne $tag","$release.name -cne $title","$name -cnotin $names"):
            self.assertIn(k,script)
        self.assertEqual(len(NAMES),9)
        for n in NAMES:self.assertIn(n,script)
        self.assertIn("owner_gui_cancel_install",TRUE)
        self.assertIn("binary_distributed",FALSE)
        with self.assertRaises(ValueError):verify({},"1"*64,"2"*64,"3"*64,{},[])

if __name__=="__main__":
    unittest.main()
