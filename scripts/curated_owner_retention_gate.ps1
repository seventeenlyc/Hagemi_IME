# Exact dispatch guard shared by the owner retention and its disposable tests.
. (Join-Path $PSScriptRoot 'owner_trial_gate.ps1')
function Test-CuratedOwnerRetentionDispatch {
  return ((Test-OwnerTrialDispatch $env:GITHUB_REPOSITORY $env:GITHUB_REF $env:GITHUB_EVENT_NAME $env:GITHUB_ACTOR $env:GITHUB_ACTOR_ID $env:GITHUB_TRIGGERING_ACTOR $env:OWNER_PRIVATE_DRAFT) -and
    $env:GITHUB_WORKFLOW_REF -ceq 'seventeenlyc/Hagemi_IME/.github/workflows/retain_curated_owner_trial.yml@refs/heads/main' -and
    $env:GITHUB_SHA -cmatch '^[0-9a-f]{64}$' -and $env:OWNER_EXPECTED_MAIN -ceq $env:GITHUB_SHA)
}
