$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\scripts\native_build_environment.ps1')
$tempBase = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$temp = Join-Path $tempBase ('hagemi-boost-helper-test-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    # Structural test only: do not launch a compiler, download files, or use real libraries.
    $toolchain = [PSCustomObject]@{
        VcVars='C:\Program Files\Example Visual Studio\VC\Auxiliary\Build\vcvarsall.bat'
        Tools='C:\Program Files\Example Visual Studio\VC\Tools\MSVC\14.44.1234'
        VersionSelector='14.44'
    }
    Push-Location $temp
    try {
        Set-Content -LiteralPath 'project-config.jam' -Value 'original bootstrap fixture'
        Write-HagemiBoostVs2026Config $toolchain $temp
        $x86=Get-Content -LiteralPath 'hagemi-v143-x86.bat' -Raw
        $x64=Get-Content -LiteralPath 'hagemi-v143-x64.bat' -Raw
        $jam=Get-Content -LiteralPath 'project-config.jam' -Raw
        if ($x86 -notlike '*x64_x86 -vcvars_ver=14.44*' -or $x64 -notlike '* x64 -vcvars_ver=14.44*' -or
            $jam -notlike '*using msvc : 14.3*' -or $jam -notlike '*<setup-i386>*hagemi-v143-x86.bat*' -or
            $jam -notlike '*<setup-amd64>*hagemi-v143-x64.bat*') { throw 'Wrong explicit Boost setup.' }
        if ((Get-Content -LiteralPath 'project-config.bootstrap.jam' -Raw).Trim() -ne 'original bootstrap fixture') {
            throw 'Bootstrap config was not preserved.'
        }
    } finally { Pop-Location }
    $failed=$false
    try { Assert-HagemiBoostReleaseLibraries $temp } catch { $failed=$true }
    if (-not $failed) { throw 'Missing library unexpectedly accepted.' }
    $stage=Join-Path $temp 'stage\lib'
    New-Item -ItemType Directory -Path $stage -Force | Out-Null
    foreach ($arch in @('32','64')) {
        foreach ($lib in @('filesystem','json','locale','regex','serialization','thread')) {
            [IO.File]::WriteAllBytes((Join-Path $stage "libboost_$lib-vc143-mt-s-x$arch-1_84.lib"),[byte[]]@(1))
        }
    }
    Assert-HagemiBoostReleaseLibraries $temp
    [IO.File]::WriteAllBytes((Join-Path $stage 'libboost_filesystem-vc143-mt-s-x64-1_84.lib'),[byte[]]@())
    $failed=$false
    try { Assert-HagemiBoostReleaseLibraries $temp } catch { $failed=$true }
    if (-not $failed) { throw 'Empty library unexpectedly accepted.' }
    Write-Host 'Native environment helper structural checks passed (no real build).'
} finally {
    $resolved=(Resolve-Path -LiteralPath $temp).Path
    if ($resolved -eq [IO.Path]::GetFullPath($temp) -and
        $resolved.StartsWith($tempBase,[System.StringComparison]::OrdinalIgnoreCase) -and
        (Split-Path -Leaf $resolved) -like 'hagemi-boost-helper-test-*') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
