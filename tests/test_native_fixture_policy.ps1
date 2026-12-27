$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../scripts/native_fixture_policy.ps1')
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$names = @('GITHUB_ACTIONS','RUNNER_ENVIRONMENT','RUNNER_OS','GITHUB_REPOSITORY','HAGEMI_NATIVE_PROVIDER_FIXTURE','GITHUB_WORKSPACE','GITHUB_EVENT_NAME','GITHUB_REF')
$old = @{}
foreach ($name in $names) { $old[$name] = [Environment]::GetEnvironmentVariable($name,'Process') }
function Expect([bool]$Expected,[string]$Label) {
    if ((Test-HagemiNativeFixtureMode -Root $Root) -ne $Expected) { throw "Fixture policy regression: $Label" }
}
try {
    $env:GITHUB_ACTIONS='true'; $env:RUNNER_ENVIRONMENT='github-hosted'; $env:RUNNER_OS='Windows'
    $env:GITHUB_REPOSITORY='seventeenlyc/Hagemi_IME'; $env:GITHUB_WORKSPACE=$Root
    $env:HAGEMI_NATIVE_PROVIDER_FIXTURE='1'; $env:GITHUB_EVENT_NAME='pull_request'; $env:GITHUB_REF='refs/pull/12/merge'
    Expect $true 'PR'
    foreach ($event in @('push','workflow_dispatch')) {
        $env:GITHUB_EVENT_NAME=$event; $env:GITHUB_REF='refs/heads/main'
        Expect $true "$event main integration gate"
        $env:HAGEMI_NATIVE_PROVIDER_FIXTURE='0'
        Expect $false "$event main distributable worker"
        $env:HAGEMI_NATIVE_PROVIDER_FIXTURE='1'; $env:GITHUB_REF='refs/heads/ai/test'
        Expect $false "$event wrong ref"
    }
    $env:GITHUB_REF='refs/heads/main'; $env:GITHUB_EVENT_NAME='pull_request_target'
    Expect $false 'privileged event'
    $env:GITHUB_EVENT_NAME='push'
    foreach ($pair in @(@('GITHUB_ACTIONS','false'),@('RUNNER_ENVIRONMENT','self-hosted'),@('RUNNER_OS','Linux'),@('GITHUB_REPOSITORY','other/repo'),@('GITHUB_WORKSPACE',(Join-Path $Root 'missing')))) {
        $saved=[Environment]::GetEnvironmentVariable($pair[0],'Process')
        [Environment]::SetEnvironmentVariable($pair[0],$pair[1],'Process')
        Expect $false $pair[0]
        [Environment]::SetEnvironmentVariable($pair[0],$saved,'Process')
    }
    Write-Host 'Native fixture policy (PR/main/release/negative cases) PASS'
} finally { foreach ($name in $names) { [Environment]::SetEnvironmentVariable($name,$old[$name],'Process') } }
