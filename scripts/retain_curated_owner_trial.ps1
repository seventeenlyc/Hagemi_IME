# Only after the same-run GUI + ordinary-account closure. Never publish or update a Release.
$ErrorActionPreference='Stop'
. ./scripts/curated_owner_retention_gate.ps1
if(-not (Test-CuratedOwnerRetentionDispatch)){throw 'Owner identity or triggering identity not authorized'}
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
# Fail closed if anything outside this independently reviewed retention slice changes.
$reviewed='bc622d95643c92a9accb9a74353ba43a3bb473b0c5a247ac2416857fe975ff07'
git fetch --no-tags --depth 1 origin $reviewed
if($LASTEXITCODE -ne 0){throw 'Reviewed curated GUI revision unavailable'}
$allowed=@(
  '.github/workflows/retain_curated_owner_trial.yml','.github/workflows/curated-owner-retention-ci.yml',
  'scripts/prepare_curated_launcher_payload.py','scripts/stage_curated_native_payload.py',
  'scripts/curated_owner_retention_gate.ps1','scripts/test_standard_first_run_closure.ps1',
  'scripts/test_owner_trial_ui.ps1','scripts/verify_curated_owner_retention.py',
  'scripts/retain_curated_owner_trial.ps1','tests/test_curated_owner_retention.py','docs/CURATED_OWNER_RETENTION.md'
)
$changed=@(git diff --name-only --no-renames $reviewed $env:GITHUB_SHA --)
if($LASTEXITCODE -ne 0 -or $changed.Count -ne $allowed.Count){throw 'Curated owner retention source scope mismatch'}
foreach($path in $changed){if($path -cnotin $allowed){throw 'Unexpected change since reviewed GUI acceptance'}}
$commit=$env:GITHUB_SHA
$short=$commit.Substring(0,12)
$tag="hagemi-curated-owner-trial-$commit"
$title="Hagemi IME curated OWNER trial $short"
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
# Re-read the actually tested binaries, exact nine proofs and untouched staged tree.
python scripts/verify_curated_owner_retention.py
if($LASTEXITCODE -ne 0){throw 'Curated exact same-run evidence binding failed'}
$evidence=Join-Path $env:RUNNER_TEMP 'hagemi-087-evidence'
$setup=Join-Path $env:RUNNER_TEMP 'hagemi-103-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
$build=Get-Content -LiteralPath (Join-Path $evidence 'native-build.json') -Raw | ConvertFrom-Json
$dir=Join-Path $env:RUNNER_TEMP 'hagemi-curated-owner-104-draft'
if(Test-Path -LiteralPath $dir){throw 'Existing draft staging directory refused'}
[void](New-Item -ItemType Directory -Path $dir)
$binary="HagemiIME-Setup-$short-curated-owner-trial.exe"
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
Copy-Item -LiteralPath 'docs/CURATED_OWNER_RETENTION.md' -Destination $dir
$proofs=@('generation.manifest','staging.json','curated-generation.manifest','curated-staging.json','reviewed-projection.json','native-generation.manifest','native-staging.json','native-build.json','native-closure.json')
foreach($name in $proofs){
  Copy-Item -LiteralPath (Join-Path $evidence $name) -Destination $dir
  if((Get-Digest (Join-Path $evidence $name)) -cne (Get-Digest (Join-Path $dir $name))){throw 'Copied evidence digest mismatch'}
}
python scripts/verify_curated_owner_retention.py
if($LASTEXITCODE -ne 0){throw 'Evidence changed before retention'}
foreach($name in $proofs){if((Get-Digest (Join-Path $evidence $name)) -cne (Get-Digest (Join-Path $dir $name))){throw 'Evidence copy changed before retention'}}
$names=@($binary,$source,$runtimeSource,'CURATED_OWNER_RETENTION.md')+$proofs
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
$notes=Join-Path $env:RUNNER_TEMP 'curated-owner-trial-draft-notes.txt'
[IO.File]::WriteAllText($notes,"CURATED OWNER TRIAL DRAFT, do not publish. Exact 92 member hosted GUI Cancel/Install and ordinary-user acceptance for this binary at $commit using runtime $env:BASE_SHA. Unsigned, offline only. Close administrator installer then use Win+R to run %ProgramFiles%\HagemiIME\active\x64\HagemiIME-FirstRun.exe as the ordinary user. No physical UAC/keyboard or actual original live coexistence, no complete third-party corresponding-source claim. Existing installation from another generation must be uninstalled with its own exact old setup first; do not overwrite. User data retained by default. Do not redistribute.",[Text.Encoding]::UTF8)
Require-Main
Assert-OwnerTrialBinaryBinding $setup (Join-Path $dir $binary) $build.setup_sha256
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
Write-Output ("Curated owner trial draft verified, never published: "+$release.html_url)
Write-Output ($release | ConvertTo-Json -Depth 12 -Compress)
