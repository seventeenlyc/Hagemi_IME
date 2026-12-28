# This runs only after the actual same-binary acceptance in the same runner.
# Never put the usable EXE in public Actions artifacts or publish a release.
$ErrorActionPreference='Stop'
. ./scripts/owner_trial_gate.ps1
if(-not (Test-OwnerTrialDispatch $env:GITHUB_REPOSITORY $env:GITHUB_REF $env:GITHUB_EVENT_NAME $env:GITHUB_ACTOR $env:GITHUB_ACTOR_ID $env:GITHUB_TRIGGERING_ACTOR $env:OWNER_PRIVATE_DRAFT)){throw 'Owner identity or triggering identity not authorized'}
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
   $env:RUNNER_OS -ne 'Windows' -or $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME' -or
   $env:GITHUB_EVENT_NAME -ne 'workflow_dispatch' -or $env:GITHUB_REF -ne 'refs/heads/main' -or
   $env:OWNER_PRIVATE_DRAFT -ne 'true' -or $env:GITHUB_SHA -cnotmatch '^[0-9a-f]{40}$|^[0-9a-f]{64}$'){
  throw 'Explicit owner-approved main-only hosted draft retention required'
}
$commit=$env:GITHUB_SHA
$actual=(git rev-parse HEAD).Trim();if($LASTEXITCODE -ne 0 -or $actual -cne $commit){throw 'Exact checked-out main mismatch'}
$remote = @(git ls-remote origin 'refs/heads/main')
if($LASTEXITCODE -ne 0 -or $remote.Count -ne 1 -or ($remote[0] -split "\s+")[0] -cne $commit){throw 'Main advanced; refusing retention from stale base'}
$short=$commit.Substring(0,12)
$tag="hagemi-owner-trial-$commit"
$title="Hagemi IME OWNER-ONLY offline trial $short"
$tagRef=@(git ls-remote --tags origin "refs/tags/$tag" "refs/tags/$tag^{}")
if($LASTEXITCODE -ne 0 -or $tagRef.Count -ne 0){throw 'Existing trial tag refused'}
function Read-Releases {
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
if((Read-Releases).Count -ne 0){throw 'Existing matching release refused; inspect its draft rather than overwrite'}
$dir=Join-Path $env:RUNNER_TEMP 'hagemi-owner-060-draft'
if(Test-Path -LiteralPath $dir){throw 'Existing draft staging directory refused'}
[void](New-Item -ItemType Directory -Path $dir -ErrorAction Stop)
$binary="HagemiIME-Setup-$short-owner-trial.exe"
$setup=Join-Path $env:RUNNER_TEMP 'hagemi-060-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
$setupCopy=Join-Path $env:RUNNER_TEMP 'hagemi-060-runtime/Release/HagemiIME-HostedBootstrap.exe'
$digestFile=Join-Path $env:RUNNER_TEMP 'hagemi-060-accepted-binary.sha256'
$testedDigest=[IO.File]::ReadAllText($digestFile,[Text.Encoding]::ASCII)
Assert-OwnerTrialBinaryBinding $setup $setupCopy $testedDigest
Copy-Item -LiteralPath $setup -Destination (Join-Path $dir $binary)
Assert-OwnerTrialBinaryBinding (Join-Path $dir $binary) $setup $testedDigest
$source="HagemiIME-bootstrap-source-$short.zip"
$runtimeSource="HagemiIME-preview-source-$($env:BASE_SHA.Substring(0,12)).zip"
git archive --format=zip "--output=$(Join-Path $dir $source)" $commit
if($LASTEXITCODE -ne 0){throw 'Bootstrap source archive failed'}
$base=Join-Path $env:RUNNER_TEMP 'hagemi-047-baseline'
$baseActual=(git -C $base rev-parse HEAD).Trim()
if($LASTEXITCODE -ne 0 -or $baseActual -cne $env:BASE_SHA){throw 'Pinned runtime base mismatch'}
git -C $base archive --format=zip "--output=$(Join-Path $dir $runtimeSource)" $env:BASE_SHA
if($LASTEXITCODE -ne 0){throw 'Pinned preview source archive failed'}
Copy-Item -LiteralPath 'docs/OWNER_TRIAL_HANDOFF.md' -Destination (Join-Path $dir 'OWNER_TRIAL_HANDOFF.md')
Copy-Item -LiteralPath (Join-Path $env:RUNNER_TEMP 'hagemi-060-prepared/payload/generation.manifest') -Destination (Join-Path $dir 'generation.manifest')
$names=@($binary,$source,$runtimeSource,'OWNER_TRIAL_HANDOFF.md','generation.manifest')
$hashes=@{}
$lines=@()
foreach($name in $names){
  $path=Join-Path $dir $name
  $item=Get-Item -LiteralPath $path
  if($item.Length -le 0 -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Invalid draft asset'}
  $digest=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
  $hashes[$name]=@{size=$item.Length;digest="sha256:$digest"}
  $lines+=@("$digest  $name")
}
[IO.File]::WriteAllText((Join-Path $dir 'SHA256SUMS.txt'),($lines -join "`n")+"`n",[Text.Encoding]::ASCII)
$names+=@('SHA256SUMS.txt')
$sum=Get-Item -LiteralPath (Join-Path $dir 'SHA256SUMS.txt')
$hashes[$sum.Name]=@{size=$sum.Length;digest="sha256:"+ (Get-FileHash -LiteralPath $sum.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
$notes=Join-Path $env:RUNNER_TEMP 'owner-trial-draft-notes.txt'
[IO.File]::WriteAllText($notes,"OWNER ONLY DRAFT, do not publish. Exact hosted acceptance of this binary from $commit using pinned runtime preview $env:BASE_SHA. Unsigned, basic offline input only, manual ordinary startup, no verified desktop UAC prompts, no original live coexistence or upgrade claim, incomplete third-party corresponding-source/license evidence. Do not redistribute. Source snapshots and SHA256SUMS included.",[Text.Encoding]::UTF8)
$assets=@($names | ForEach-Object {Join-Path $dir $_})
# Explicit draft flag. No update/publish/fallback path, not even on error.
gh release create $tag @assets --repo $env:GITHUB_REPOSITORY --target $commit --draft --prerelease --title $title --notes-file $notes
if($LASTEXITCODE -ne 0){throw 'Draft create/upload did not complete; inspect the draft, never retry blindly'}
$matches=Read-Releases
if($matches.Count -ne 1){throw 'Exact retained draft not independently observed'}
$release=$matches[0]
if($release.draft -isnot [bool] -or -not $release.draft -or $release.prerelease -isnot [bool] -or -not $release.prerelease -or $release.target_commitish -cne $commit -or $release.assets.Count -ne $names.Count){throw 'Draft metadata/asset count mismatch'}
$seen=@{}
foreach($asset in $release.assets){
  $name=[string]$asset.name
  if($seen.ContainsKey($name) -or -not $hashes.ContainsKey($name) -or $asset.state -cne 'uploaded' -or
     $asset.size -ne $hashes[$name].size -or $asset.digest -cne $hashes[$name].digest){throw 'Draft asset digest/size/state mismatch'}
  $seen[$name]=$true
}
Write-Output ("OWNER ONLY private draft verified, never published: "+$release.html_url)
