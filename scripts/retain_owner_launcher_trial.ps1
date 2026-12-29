# Only after the same-run GUI + ordinary-account closure. Never publish or update a Release.
$ErrorActionPreference='Stop'
. ./scripts/owner_trial_gate.ps1
if(-not (Test-OwnerTrialDispatch $env:GITHUB_REPOSITORY $env:GITHUB_REF $env:GITHUB_EVENT_NAME $env:GITHUB_ACTOR $env:GITHUB_ACTOR_ID $env:GITHUB_TRIGGERING_ACTOR $env:OWNER_PRIVATE_DRAFT)){throw 'Owner identity or triggering identity not authorized'}
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME' -or
   $env:GITHUB_EVENT_NAME -cne 'workflow_dispatch' -or $env:GITHUB_REF -cne 'refs/heads/main' -or
   $env:OWNER_PRIVATE_DRAFT -cne 'true' -or $env:OWNER_EXPECTED_MAIN -cne $env:GITHUB_SHA -or $env:GITHUB_SHA -cnotmatch '^[0-9a-f]{64}$' -or
   $env:BASE_SHA -cnotmatch '^[0-9a-f]{64}$' -or $env:PREVIEW_SHA256 -cnotmatch '^[0-9a-f]{64}$'){
  throw 'Explicit owner-approved main-only hosted draft retention required'
}
function Get-Digest([string]$path) {
  $item=Get-Item -LiteralPath $path
  if($item.PSIsContainer -or $item.Length -le 0 -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Invalid retention asset'}
  return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Require-Main {
  $actual=(git rev-parse HEAD).Trim()
  if($LASTEXITCODE -ne 0 -or $actual -cne $env:GITHUB_SHA){throw 'Exact checked-out main mismatch'}
  $remote=@(git ls-remote origin 'refs/heads/main')
  if($LASTEXITCODE -ne 0 -or $remote.Count -ne 1 -or ($remote[0] -split '\s+')[0] -cne $env:GITHUB_SHA){throw 'Main advanced; refusing stale retention'}
}
Require-Main
# The pinned runtime ZIP is intentionally the reviewed base before the owner-GUI and
# retention changes only. Refuse a future main with unreviewed runtime source changes.
git fetch --no-tags --depth 1 origin $env:BASE_SHA
if($LASTEXITCODE -ne 0){throw 'Pinned runtime revision unavailable for scope comparison'}
$allowed=@(
  '.github/workflows/owner-launcher-trial.yml','.github/workflows/retain_owner_launcher_trial.yml',
  '.github/workflows/owner-launcher-retention-ci.yml','docs/OWNER_LAUNCHER_TRIAL.md',
  'native/setup_embedded/payload.hpp','native/trial_bootstrap/CMakeLists.txt',
  'native/trial_bootstrap/bootstrap_main.cpp','scripts/generate_embedded_setup.py',
  'scripts/test_owner_trial_ui.ps1','scripts/test_standard_first_run_closure.ps1',
  'scripts/retain_owner_launcher_trial.ps1','tests/test_embedded_payload_profile.py',
  'tests/test_owner_launcher_retention.py'
)
$changed=@(git diff --name-only --no-renames $env:BASE_SHA $env:GITHUB_SHA --)
if($LASTEXITCODE -ne 0 -or $changed.Count -ne $allowed.Count){throw 'Owner trial source scope mismatch'}
foreach($path in $changed){if($path -cnotin $allowed){throw 'Unexpected source change since pinned runtime'}}
$commit=$env:GITHUB_SHA
$short=$commit.Substring(0,12)
$tag="hagemi-owner-launcher-trial-$commit"
$title="Hagemi IME OWNER-ONLY launcher trial $short"
$tagRef=@(git ls-remote --tags origin "refs/tags/$tag" "refs/tags/$tag^{}")
if($LASTEXITCODE -ne 0 -or $tagRef.Count -ne 0){throw 'Existing trial tag refused'}
function Read-MatchingReleases {
  $raw=gh api --paginate --slurp "repos/$env:GITHUB_REPOSITORY/releases?per_page=100"
  if($LASTEXITCODE -ne 0 -or -not $raw){throw 'Complete releases listing unavailable'}
  $pages=ConvertFrom-Json -InputObject ($raw -join "`n") -NoEnumerate
  if($pages -isnot [array] -or $pages.Count -lt 1){throw 'Incomplete releases page list'}
  $found=@()
  foreach($page in $pages){
    if($page -isnot [array]){throw 'Invalid releases page'}
    foreach($release in $page){
      if($null -eq $release -or [string]::IsNullOrEmpty([string]$release.tag_name)){throw 'Invalid release entry'}
      if($release.tag_name -ceq $tag -or $release.name -ceq $title){$found+=@($release)}
    }
  }
  return ,$found
}
if((Read-MatchingReleases).Count -ne 0){throw 'Existing matching release refused; inspect rather than overwrite'}
$evidence=Join-Path $env:RUNNER_TEMP 'hagemi-087-evidence'
$setup=Join-Path $env:RUNNER_TEMP 'hagemi-089-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
$probe=Join-Path $env:RUNNER_TEMP 'hagemi-087-probe/Release/HagemiIME-FirstRun-Closure-Probe.exe'
$manifest=Join-Path $evidence 'generation.manifest'
$stage=Get-Content -LiteralPath (Join-Path $evidence 'staging.json') -Raw | ConvertFrom-Json
$build=Get-Content -LiteralPath (Join-Path $evidence 'build.json') -Raw | ConvertFrom-Json
$closure=Get-Content -LiteralPath (Join-Path $evidence 'closure.json') -Raw | ConvertFrom-Json
if($stage.commit -cne $env:BASE_SHA -or $stage.runtime_zip_sha256 -cne $env:PREVIEW_SHA256 -or
   $stage.asset_count -ne 91 -or $stage.runtime_asset_count -ne 85 -or
   $build.setup_sha256 -cnotmatch '^[0-9a-f]{64}$' -or $build.probe_sha256 -cnotmatch '^[0-9a-f]{64}$' -or
   $build.manifest_sha256 -cnotmatch '^[0-9a-f]{64}$' -or
   (Get-Digest $setup) -cne $build.setup_sha256 -or (Get-Digest $probe) -cne $build.probe_sha256 -or
   (Get-Digest $manifest) -cne $build.manifest_sha256 -or $stage.candidate_manifest_sha256 -cne $build.manifest_sha256 -or
   $closure.scope -cne 'hosted_owner_launcher_acceptance' -or $closure.commit -cne $env:BASE_SHA -or
   $closure.manifest_sha256 -cne $build.manifest_sha256){throw 'Exact same-run trial evidence binding failed'}
foreach($key in @('owner_gui_cancel_install','uninstall_fixed_cli','installer_executed','first_run_executed','fresh_and_existing_profiles','simultaneous_tip_service','actual_deployer_recovery')){
  if($closure.$key -isnot [bool] -or -not $closure.$key){throw "Missing required trial evidence: $key"}
}
foreach($key in @('uac_prompt_verified','binary_distributed','physical_desktop_verified','production_release_ready','public_release_allowed')){
  if($closure.$key -isnot [bool] -or $closure.$key){throw "Unexpected trial evidence claim: $key"}
}
$dir=Join-Path $env:RUNNER_TEMP 'hagemi-owner-090-draft'
if(Test-Path -LiteralPath $dir){throw 'Existing draft staging directory refused'}
[void](New-Item -ItemType Directory -Path $dir)
$binary="HagemiIME-Setup-$short-owner-trial.exe"
Copy-Item -LiteralPath $setup -Destination (Join-Path $dir $binary)
if((Get-Digest (Join-Path $dir $binary)) -cne $build.setup_sha256 -or (Get-Digest $setup) -cne $build.setup_sha256){throw 'Tested binary copy mismatch'}
$source="HagemiIME-bootstrap-source-$short.zip"
$runtimeSource="HagemiIME-preview-source-$($env:BASE_SHA.Substring(0,12)).zip"
git archive --format=zip "--output=$(Join-Path $dir $source)" $commit
if($LASTEXITCODE -ne 0){throw 'Bootstrap source archive failed'}
$base=Join-Path $env:RUNNER_TEMP 'hagemi-087-canonical'
$baseActual=(git -C $base rev-parse HEAD).Trim()
if($LASTEXITCODE -ne 0 -or $baseActual -cne $env:BASE_SHA){throw 'Pinned runtime base mismatch'}
git -C $base archive --format=zip "--output=$(Join-Path $dir $runtimeSource)" $env:BASE_SHA
if($LASTEXITCODE -ne 0){throw 'Pinned preview source archive failed'}
Copy-Item -LiteralPath 'docs/OWNER_LAUNCHER_TRIAL.md' -Destination $dir
foreach($name in @('generation.manifest','staging.json','build.json','closure.json','owner.manifest','launcher.manifest')){
  Copy-Item -LiteralPath (Join-Path $evidence $name) -Destination $dir
}
$names=@($binary,$source,$runtimeSource,'OWNER_LAUNCHER_TRIAL.md','generation.manifest','staging.json','build.json','closure.json','owner.manifest','launcher.manifest')
$hashes=@{}; $lines=@()
foreach($name in $names){
  $path=Join-Path $dir $name
  $digest=Get-Digest $path
  $hashes[$name]=@{size=(Get-Item -LiteralPath $path).Length;digest="sha256:$digest"}
  $lines+=@("$digest  $name")
}
$sumPath=Join-Path $dir 'SHA256SUMS.txt'
[IO.File]::WriteAllText($sumPath,($lines -join "`n")+"`n",[Text.Encoding]::ASCII)
$names+=@('SHA256SUMS.txt')
$hashes['SHA256SUMS.txt']=@{size=(Get-Item -LiteralPath $sumPath).Length;digest="sha256:$(Get-Digest $sumPath)"}
$notes=Join-Path $env:RUNNER_TEMP 'owner-launcher-trial-draft-notes.txt'
[IO.File]::WriteAllText($notes,"OWNER ONLY DRAFT, do not publish. Exact hosted GUI Cancel/Install and ordinary-user acceptance for this binary at $commit using runtime $env:BASE_SHA. Unsigned, offline only. Close administrator installer then use Win+R to run %ProgramFiles%\HagemiIME\active\x64\HagemiIME-FirstRun.exe as the ordinary user. No physical UAC/keyboard or actual original live coexistence, no complete third-party corresponding-source claim. Do not redistribute.",[Text.Encoding]::UTF8)
Require-Main
$assets=@($names | ForEach-Object {Join-Path $dir $_})
# Explicit draft; no public upload, update, publish, or fallback even on failure.
gh release create $tag @assets --repo $env:GITHUB_REPOSITORY --target $commit --draft --prerelease --title $title --notes-file $notes
if($LASTEXITCODE -ne 0){throw 'Draft create/upload incomplete; inspect, never retry blindly'}
$matches=Read-MatchingReleases
if($matches.Count -ne 1){throw 'Exact retained draft not independently observed'}
$release=$matches[0]
if($release.draft -isnot [bool] -or -not $release.draft -or $release.prerelease -isnot [bool] -or -not $release.prerelease -or $release.tag_name -cne $tag -or $release.name -cne $title -or $release.target_commitish -cne $commit -or $release.assets.Count -ne $names.Count){throw 'Draft metadata/asset count mismatch'}
$seen=@{}
foreach($asset in $release.assets){
  $name=[string]$asset.name
  if($name -cnotin $names -or $seen.ContainsKey($name) -or -not $hashes.ContainsKey($name) -or $asset.state -cne 'uploaded' -or
     $asset.size -ne $hashes[$name].size -or $asset.digest -cne $hashes[$name].digest){throw 'Draft asset digest/size/state mismatch'}
  $seen[$name]=$true
}
Write-Output ("OWNER ONLY private draft verified, never published: "+$release.html_url)
