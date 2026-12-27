# Only isolated hosted test jobs can opt in. Release packaging explicitly opts out.
function Test-HagemiNativeFixtureMode {
    param([Parameter(Mandatory)][string]$Root)
    if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
        $env:RUNNER_OS -ne 'Windows' -or $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME' -or
        $env:HAGEMI_NATIVE_PROVIDER_FIXTURE -ne '1' -or !$env:GITHUB_WORKSPACE) { return $false }
    $allowedEvent = $env:GITHUB_EVENT_NAME -eq 'pull_request' -or
        (($env:GITHUB_EVENT_NAME -eq 'push' -or $env:GITHUB_EVENT_NAME -eq 'workflow_dispatch') -and
            $env:GITHUB_REF -eq 'refs/heads/main')
    if (!$allowedEvent) { return $false }
    $workspace = Resolve-Path -LiteralPath $env:GITHUB_WORKSPACE -ErrorAction SilentlyContinue
    return ($null -ne $workspace -and $Root -eq $workspace.Path)
}
