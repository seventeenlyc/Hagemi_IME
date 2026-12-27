param(
    [Parameter(Mandatory = $true)][string]$SpecPath,
    [Parameter(Mandatory = $true)][string]$SourceRoot,
    [Parameter(Mandatory = $true)][string]$StageDir
)
$ErrorActionPreference = "Stop"
# Tool install and compilation only on a disposable hosted runner of this repo.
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
if ($Lock.pinned_version -ne '3.13' -or $Lock.official_source_url -ne 'https://sourceforge.net/projects/nsis/files/NSIS%203/3.13/nsis-3.13-setup.exe/download' -or
    $Lock.official_mirror_url -ne 'https://master.dl.sourceforge.net/project/nsis/NSIS%203/3.13/nsis-3.13-setup.exe' -or
    $Lock.installer_sha256 -cnotmatch '^[0-9a-f]{64}$') { throw 'Invalid NSIS lock' }
& python (Join-Path $Repo 'scripts/installer_package_slice.py') $SpecPath --source-root $SourceRoot --stage-dir $StageDir
if ($LASTEXITCODE -ne 0) { throw "Staging failed: $LASTEXITCODE" }
$NsiScript = Join-Path $StageDir 'hagemi_ime_experimental.nsi'
if (!(Test-Path $NsiScript -PathType Leaf)) { throw 'Missing generated NSIS script' }
$Scratch = Join-Path $env:RUNNER_TEMP ('hagemi-nsis-' + [guid]::NewGuid().ToString('N'))
if ($Scratch -match '\s' -or $Scratch -match '[^\x21-\x7e]') { throw 'Unexpected tool path' }
New-Item -ItemType Directory -Path $Scratch | Out-Null
$Installer = Join-Path $Scratch 'nsis-3.13-setup.exe'
$ToolDir = Join-Path $Scratch 'tool'
# The SourceForge web landing endpoint sometimes returns HTML instead of the
# binary. Try only the two pinned official URLs; never change/skip the hash.
$Verified = $false
foreach ($Url in @($Lock.official_mirror_url, $Lock.official_source_url)) {
    try {
        Invoke-WebRequest -Uri $Url -OutFile $Installer -TimeoutSec 120
        $Actual = (Get-FileHash $Installer -Algorithm SHA256).Hash.ToLowerInvariant()
        Write-Host ("NSIS download candidate: bytes={0}, sha256={1}" -f (Get-Item $Installer).Length, $Actual)
        if ($Actual -ceq $Lock.installer_sha256) { $Verified = $true; break }
    } catch {
        Write-Warning 'Official NSIS download attempt failed'
    }
}
if (!$Verified) { throw 'No official NSIS download matched the pinned installer checksum' }
$Process = Start-Process -FilePath $Installer -ArgumentList @('/S', "/D=$ToolDir") -PassThru
if (!$Process.WaitForExit(120000)) { $Process.Kill(); throw 'NSIS tool setup timed out' }
if ($Process.ExitCode -ne 0) { throw "NSIS tool setup failed: $($Process.ExitCode)" }
$Makensis = Join-Path $ToolDir 'makensis.exe'
if (!(Test-Path $Makensis -PathType Leaf)) { throw 'Missing installed compiler' }
Push-Location $StageDir
try {
    & $Makensis /V3 /WX $NsiScript
    if ($LASTEXITCODE -ne 0) { throw "makensis failed: $LASTEXITCODE" }
    $Output = Join-Path $StageDir 'HagemiIME-experimental-setup.exe'
    if (!(Test-Path $Output -PathType Leaf) -or (Get-Item $Output).Length -le 0) { throw 'Missing experimental package' }
    Get-FileHash $Output -Algorithm SHA256
} finally { Pop-Location }
# NEVER run the generated package.
