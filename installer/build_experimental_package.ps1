param(
    [Parameter(Mandatory = $true)][string]$SpecPath,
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
foreach ($path in @($SpecPath, $SourceRoot, $StageDir)) {
    $full = [IO.Path]::GetFullPath($path)
    if (!$full.StartsWith($Temp, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Experimental test inputs/outputs must be in runner temporary directory'
    }
}
$SpecPath = [IO.Path]::GetFullPath($SpecPath)
$SourceRoot = [IO.Path]::GetFullPath($SourceRoot)
$StageDir = [IO.Path]::GetFullPath($StageDir)
$Lock = Get-Content (Join-Path $PSScriptRoot 'nsis_toolchain.lock.json') -Raw | ConvertFrom-Json
if ($Lock.pinned_version -ne '3.13' -or
    $Lock.official_portable_source_url -ne 'https://sourceforge.net/projects/nsis/files/NSIS%203/3.13/nsis-3.13.zip/download' -or
    $Lock.portable_mirror_url -ne 'https://github.com/tauri-apps/binary-releases/releases/download/nsis-3.13/nsis-3.13.zip' -or
    $Lock.archive_sha256 -cnotmatch '^[0-9a-f]{64}$' -or
    $Lock.archive_sha1 -cnotmatch '^[0-9a-f]{40}$' -or
    $Lock.nsis_stub_sha1 -cnotmatch '^[0-9a-f]{40}$' -or
    $Lock.compiler_member -cne 'nsis-3.13/Bin/makensis.exe' -or
    $Lock.compiler_sha256 -cnotmatch '^[0-9a-f]{64}$') { throw 'Invalid NSIS lock' }
& python (Join-Path $Repo 'scripts/installer_package_slice.py') $SpecPath --source-root $SourceRoot --stage-dir $StageDir
if ($LASTEXITCODE -ne 0) { throw "Staging failed: $LASTEXITCODE" }
$NsiScript = Join-Path $StageDir 'hagemi_ime_experimental.nsi'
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
    $Output = Join-Path $StageDir 'HagemiIME-experimental-setup.exe'
    if (!(Test-Path $Output -PathType Leaf) -or (Get-Item $Output).Length -le 0) { throw 'Missing experimental package' }
    Get-FileHash $Output -Algorithm SHA256
} finally { Pop-Location }
# NEVER run the generated package.
