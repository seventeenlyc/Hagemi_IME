"""Offline consistency gates; no release creation or Windows execution here."""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class RetentionWorkflow(unittest.TestCase):
    def test_exact_acceptance_steps(self):
        original = (ROOT / ".github/workflows/owner-launcher-trial.yml").read_text()
        private = (ROOT / ".github/workflows/retain_owner_launcher_trial.yml").read_text()
        # The actual acceptance environment and every step must be identical.
        # Comparing the emitted YAML block is intentionally stricter than semantic equality.
        def acceptance(text, end):
            return text[text.index("    runs-on: windows-2022"):text.index(end)]
        self.assertEqual(acceptance(original, "      - uses: actions/upload-artifact@"),
                         acceptance(private, "      - name: Retain exact same-run"))
        prefix = private[:private.index("    runs-on: windows-2022")]
        self.assertIn("on:\n  workflow_dispatch:\n", prefix)
        self.assertNotIn("  push:", prefix)
        self.assertNotIn("  pull_request:", prefix)
        for guard in ("owner_private_draft:", "required: true", "type: boolean", "default: false",
                      "github.ref == 'refs/heads/main'", "github.actor == 'seventeenlyc'",
                      "github.actor_id == '233707199'", "github.triggering_actor == 'seventeenlyc'",
                      "inputs.owner_private_draft == true", "inputs.expected_main == github.sha", "expected_main:", "type: string", "contents: write",
                      "group: hagemi-owner-launcher-retention", "cancel-in-progress: false"):
            self.assertIn(guard, prefix)
        self.assertIn("permissions:\n  contents: read\n  actions: read", prefix)
        self.assertTrue(private.rstrip().endswith("& ./scripts/retain_owner_launcher_trial.ps1"))
        self.assertNotIn("upload-artifact", private)

    def test_retention_has_no_update_or_publication_commands(self):
        source = (ROOT / "scripts/retain_owner_launcher_trial.ps1").read_text()
        commands = [line.strip() for line in source.splitlines() if line.strip().startswith("gh release ")]
        self.assertEqual(len(commands), 1)
        self.assertIn("gh release create", commands[0])
        self.assertIn("--draft --prerelease", commands[0])
        for guard in ("Test-OwnerTrialDispatch", "Require-Main", "Read-MatchingReleases",
                      "$env:OWNER_EXPECTED_MAIN -cne $env:GITHUB_SHA", "git diff --name-only --no-renames",
                      "owner_gui_cancel_install", "first_run_executed", "actual_deployer_recovery",
                      "setup_sha256", "manifest_sha256", "public_release_allowed",
                      "$asset.digest -cne $hashes[$name].digest", "$release.tag_name -cne $tag",
                      "$release.name -cne $title", "$name -cnotin $names"):
            self.assertIn(guard, source)

if __name__ == "__main__":
    unittest.main()
