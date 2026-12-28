param(
    [Parameter(Mandatory = $true)][string]$SourceRoot,
    [Parameter(Mandatory = $true)][string]$StageDir
)
$ErrorActionPreference = "Stop"
# Portable tool extraction and compilation only on a disposable hosted runner of this repo.
if (!$IsWindows -or $env:GITHUB_ACTIONS -ne 'true' -or
    $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
    $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME' -or
    !$env:RUNNER_TEMP -or !$env:GITHUB_WORKSPACE) {
    throw 'Experimental NSIS build requires the repository GitHub-hosted Windows runner'
}
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ($Repo -ne (Resolve-Path $env:GITHUB_WORKSPACE).Path) { throw 'Wrong checkout' }
$Temp = [IO.Path]::GetFullPath($env:RUNNER_TEMP).TrimEnd('\') + '\'
foreach ($path in @($SourceRoot, $StageDir)) {
    $full = [IO.Path]::GetFullPath($path)
    if (!$full.StartsWith($Temp, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Experimental test inputs/outputs must be in runner temporary directory'
    }
}
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
$StageDir = [IO.Path]::GetFullPath($StageDir)
$Lock = Get-Content (Join-Path $PSScriptRoot 'nsis_toolchain.lock.json') -Raw | ConvertFrom-Json
if ($Lock.tool -cne 'NSIS' -or $Lock.pinned_version -cne '3.13' -or
    $Lock.official_portable_source_url -ne 'https://sourceforge.net/projects/nsis/files/NSIS%203/3.13/nsis-3.13.zip/download' -or
    $Lock.portable_mirror_url -ne 'https://github.com/tauri-apps/binary-releases/releases/download/nsis-3.13/nsis-3.13.zip' -or
    $Lock.archive_sha256 -cne 'ba63dffc4410ee89193e1cb5a41989991bd77c61068da17e3156d136b7b0b3d8' -or
    $Lock.archive_sha1 -cne 'db14f8af2ea346b786c6ae19343f61aaf5e09b8e' -or
    $Lock.nsis_stub_sha1 -cne '6d45d4e8ccf18fe1fdac9164058f356102a2ecf2' -or
    $Lock.compiler_member -cne 'nsis-3.13/Bin/makensis.exe' -or
    $Lock.compiler_sha256 -cne '65343c225ec88393cc4453b0963caf63f763f42f48cb55736d51893ff2e29d4a') { throw 'Invalid NSIS lock' }
$PackageTool = Join-Path $Repo 'scripts/build_real_nsis_payload.py'
$prepared = & python $PackageTool prepare $SourceRoot $StageDir
if ($LASTEXITCODE -ne 0) { throw 'Real payload packaging input refused' }
$InputReport = Join-Path $StageDir 'input-report.json'
($prepared -join "`n") | Set-Content -LiteralPath $InputReport -Encoding utf8
$validatedReport = & python $PackageTool validate-report $InputReport
if ($LASTEXITCODE -ne 0) { throw 'Real payload report contract mismatch' }
$report = ($validatedReport -join "`n") | ConvertFrom-Json
$NsiScript = Join-Path $StageDir 'HagemiIME-EXPERIMENTAL-real-payload.nsi'
if (!(Test-Path $NsiScript -PathType Leaf)) { throw 'Missing generated NSIS script' }
$Scratch = Join-Path $env:RUNNER_TEMP ('hagemi-nsis-' + [guid]::NewGuid().ToString('N'))
if ($Scratch -match '\s' -or $Scratch -match '[^\x21-\x7e]') { throw 'Unexpected tool path' }
New-Item -ItemType Directory -Path $Scratch | Out-Null
$Archive = Join-Path $Scratch 'nsis-3.13.zip'
$ToolDir = Join-Path $Scratch 'tool'
# The official download landing pages yielded nonmatching files in CI.
# Tauri publishes the original portable ZIP; the immutable SHA-256 is read
# from its release asset, and the upstream ZIP SHA-1 matches Tauri's lock.
Invoke-WebRequest -Uri $Lock.portable_mirror_url -OutFile $Archive -TimeoutSec 120
if ((Get-FileHash $Archive -Algorithm SHA256).Hash.ToLowerInvariant() -cne $Lock.archive_sha256 -or
    (Get-FileHash $Archive -Algorithm SHA1).Hash.ToLowerInvariant() -cne $Lock.archive_sha1) {
    throw 'Pinned NSIS portable archive checksum mismatch'
}
Write-Host 'Pinned NSIS portable archive SHA-256 and secondary SHA-1 match'
Expand-Archive -LiteralPath $Archive -DestinationPath $ToolDir
$NsisRoot = Join-Path $ToolDir 'nsis-3.13'
$Stub = Join-Path $NsisRoot 'NSIS.exe'
$Makensis = Join-Path $ToolDir ($Lock.compiler_member.Replace('/', '\'))
if (!(Test-Path $Stub -PathType Leaf) -or
    (Get-FileHash -LiteralPath $Stub -Algorithm SHA1).Hash.ToLowerInvariant() -cne $Lock.nsis_stub_sha1 -or
    !(Test-Path $Makensis -PathType Leaf) -or
    (Get-FileHash -LiteralPath $Makensis -Algorithm SHA256).Hash.ToLowerInvariant() -cne $Lock.compiler_sha256) {
    throw 'Pinned NSIS stub or compiler member hash mismatch'
}
# The secondary Tauri hash is for NSIS.exe (stub), not the compiler.
# Pin the real Bin/makensis.exe SHA-256 from the independently verified ZIP.
$env:NSISDIR = $NsisRoot
Write-Host 'Pinned NSIS stub/actual compiler member hashes match'
Push-Location $StageDir
try {
    & $Makensis /V3 /WX $NsiScript
    if ($LASTEXITCODE -ne 0) { throw "makensis failed: $LASTEXITCODE" }
    $Output = Join-Path $StageDir 'HagemiIME-EXPERIMENTAL-real-payload.exe'
    if (!(Test-Path $Output -PathType Leaf) -or (Get-Item $Output).Length -le 0) { throw 'Missing real experimental package' }
    Get-FileHash $Output -Algorithm SHA256
} finally { Pop-Location }
# NEVER run the generated package.
# Inspect our own built archive without executing its installer stub.
$Unpacked = Join-Path $Scratch 'readback'
New-Item -ItemType Directory -Path $Unpacked | Out-Null
$SevenZip = Join-Path $env:ProgramFiles '7-Zip\7z.exe'
if (!(Test-Path -LiteralPath $SevenZip -PathType Leaf)) { throw 'Hosted readback tool missing' }
$ListFile = Join-Path $Scratch 'compiled-member-list.txt'
& $SevenZip l -slt $Output | Set-Content -LiteralPath $ListFile -Encoding utf8
if ($LASTEXITCODE -ne 0) { throw 'Compiled archive member listing failed' }
& python $PackageTool verify-listing (Join-Path $StageDir 'payload') $ListFile
if ($LASTEXITCODE -ne 0) { throw 'Duplicate or unexpected compiled payload member' }
& $SevenZip x $Output "-o$Unpacked" -y
if ($LASTEXITCODE -ne 0) { throw 'Compiled payload readback failed' }
$Exact = $Unpacked
$children = @(Get-ChildItem -LiteralPath $Unpacked -Force)
if ($children.Count -eq 1 -and $children[0].PSIsContainer -and $children[0].Name -ceq '$INSTDIR') {
    $Exact = $children[0].FullName
}
& python $PackageTool verify-tree $Exact
if ($LASTEXITCODE -ne 0) { throw 'Compiled payload inventory does not match' }
& python $PackageTool verify-tree (Join-Path $StageDir 'payload')
if ($LASTEXITCODE -ne 0) { throw 'Source package inventory changed' }
$report | Add-Member -NotePropertyName compiled_exe_sha256 -NotePropertyValue (Get-FileHash -LiteralPath $Output -Algorithm SHA256).Hash.ToLowerInvariant()
$report | Add-Member -NotePropertyName compiled_exe_bytes -NotePropertyValue (Get-Item -LiteralPath $Output).Length
$report | Add-Member -NotePropertyName readback_verified -NotePropertyValue $true
$report | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $StageDir 'build-only-report.json') -Encoding utf8
Write-Host 'EXPERIMENTAL real NSIS payload: actual compiled EXE + independently re-extracted 85/85 members verified; not executed.'
