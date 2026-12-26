# Build-only toolchain checks. No installation, global PATH edits or repository writes.
function Get-HagemiNativeToolchain {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
        throw 'Visual Studio Installer vswhere.exe is required (VS 2022 or 2026 with v143).'
    }
    $instances = & $vswhere -all -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json
    if ($LASTEXITCODE -ne 0) { throw 'vswhere failed to enumerate C++ toolchains.' }
    $instances = @($instances | ConvertFrom-Json | Where-Object {
        $_.isComplete -and $_.isLaunchable -and ([version]$_.installationVersion).Major -in @(17,18)
    } | Sort-Object {([version]$_.installationVersion).Major})
    $errors = @()
    foreach ($instance in $instances) {
        $root = $instance.installationPath
        $versionFile = Join-Path $root 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.v143.default.txt'
        if (-not (Test-Path -LiteralPath $versionFile -PathType Leaf)) {
            # VS 2022 may expose v143 as its default rather than a named version file.
            if (([version]$instance.installationVersion).Major -eq 17) {
                $versionFile = Join-Path $root 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt'
            }
        }
        if (-not (Test-Path -LiteralPath $versionFile -PathType Leaf)) {
            $errors += "$root : v143 MSVC not installed"
            continue
        }
        $version = (Get-Content -LiteralPath $versionFile -Raw).Trim()
        if ($version -notmatch '^14\.(3[0-9]|4[0-4])\.\d+$') {
            $errors += "$root : expected v143, got $version"
            continue
        }
        $tools = Join-Path $root "VC\Tools\MSVC\$version"
        $vcvars = Join-Path $root 'VC\Auxiliary\Build\vcvarsall.bat'
        $requiredFiles = @(
            (Join-Path $tools 'bin\Hostx64\x64\cl.exe')
            (Join-Path $tools 'bin\Hostx64\x86\cl.exe')
            (Join-Path $tools 'atlmfc\include\atlbase.h')
            (Join-Path $tools 'atlmfc\include\atltypes.h')
            (Join-Path $tools 'atlmfc\include\afxres.h')
            (Join-Path $tools 'atlmfc\lib\x64\atls.lib')
            (Join-Path $tools 'atlmfc\lib\x86\atls.lib')
            $vcvars
        )
        $missing = @($requiredFiles | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
        if ($missing.Count) {
            $errors += "$root v143 $version missing: $($missing -join ', ')"
            continue
        }
        $major = ([version]$instance.installationVersion).Major
        $generator = if ($major -eq 18) {'Visual Studio 18 2026'} else {'Visual Studio 17 2022'}
        $helpText = (& cmake --help | Out-String)
        if ($LASTEXITCODE -ne 0 -or -not $helpText.Contains($generator)) {
            $errors += "$root : CMake lacks $generator generator"
            continue
        }
        return [PSCustomObject]@{
            Root=$root; Major=$major; Version=$version
            VersionSelector=($version -replace '\.\d+$','')
            Tools=$tools; VcVars=$vcvars; Generator=$generator
        }
    }
    throw ("No supported v143 toolchain with ATL/MFC and CMake generator found. Install MSVC v143 x64/x86, ATL v143 x64/x86 and MFC v143 x64/x86 in Visual Studio Installer. " + ($errors -join '; '))
}

function Enter-HagemiNativeToolchain($Toolchain) {
    # An already-correct developer shell needs no second vcvarsall call.
    # Repeated activation can expand PATH beyond cmd.exe's command-line limit.
    $existing = Get-Command cl.exe -CommandType Application -ErrorAction SilentlyContinue
    if ($existing -and $existing.Source.StartsWith($Toolchain.Tools + '\',[StringComparison]::OrdinalIgnoreCase) -and
        $env:VCToolsInstallDir -and $env:VCToolsInstallDir.TrimEnd('\') -eq $Toolchain.Tools -and
        $env:INCLUDE -like ('*' + (Join-Path $Toolchain.Tools 'atlmfc\include') + '*') -and
        $env:LIB -like ('*' + (Join-Path $Toolchain.Tools 'atlmfc\lib\x64') + '*')) {
        $env:MSBUILDDISABLENODEREUSE = '1'
        return
    }
    # Import only this process's developer-shell environment.
    $bat = $Toolchain.VcVars
    $selector = $Toolchain.VersionSelector
    $lines = & cmd.exe /d /c "call `"$bat`" x64 -vcvars_ver=$selector >nul && set"
    if ($LASTEXITCODE -ne 0) { throw 'vcvarsall v143 failed.' }
    foreach ($line in $lines) {
        if ($line -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
        }
    }
    $env:MSBUILDDISABLENODEREUSE = '1'
    $actual = (Get-Command cl.exe -CommandType Application).Source
    if (-not $actual.StartsWith($Toolchain.Tools + '\',[StringComparison]::OrdinalIgnoreCase)) {
        throw "Selected compiler is not the verified v143 toolchain: $actual"
    }
}

function Assert-HagemiBoostReleaseLibraries([string]$BoostRoot) {
    foreach ($arch in @('32','64')) {
        foreach ($lib in @('filesystem','json','locale','regex','serialization','thread')) {
            $name = "libboost_$lib-vc143-mt-s-x$arch-1_84.lib"
            $p = Join-Path $BoostRoot "stage\lib\$name"
            if (-not (Test-Path -LiteralPath $p -PathType Leaf) -or (Get-Item -LiteralPath $p).Length -eq 0) {
                throw "Expected Boost release static library missing: $name"
            }
        }
    }
}

function Write-HagemiBoostVs2026Config($Toolchain, [string]$BoostRoot) {
    # Must be called after a successful bootstrap in that build's Boost source directory.
    if ((Resolve-Path -LiteralPath '.').Path -ne (Resolve-Path -LiteralPath $BoostRoot).Path) { throw 'Boost setup directory mismatch.' }
    foreach ($item in @(@('x86','x64_x86'),@('x64','x64'))) {
        $body = "@echo off" + "`r`n" + 'call "' + $Toolchain.VcVars + '" ' + $item[1] + ' -vcvars_ver=' + $Toolchain.VersionSelector + "`r`nexit /b %errorlevel%" + "`r`n"
        Set-Content -LiteralPath "hagemi-v143-$($item[0]).bat" -Value $body -Encoding ascii -NoNewline
    }
    $root = $BoostRoot.Replace('\','/')
    $compiler = (Join-Path $Toolchain.Tools 'bin\Hostx64\x64\cl.exe').Replace('\','/')
    Copy-Item -LiteralPath 'project-config.jam' -Destination 'project-config.bootstrap.jam'
    $jam = @"
import option ;
using msvc : 14.3 : "$compiler" : <setup-i386>"$root/hagemi-v143-x86.bat" <setup-amd64>"$root/hagemi-v143-x64.bat" ;
option.set keep-going : false ;
"@
    Set-Content -LiteralPath 'project-config.jam' -Value $jam -Encoding ascii
}

function Build-HagemiBoostOnVs2026($Toolchain, [string]$BoostRoot) {
    # Boost 1.84 only auto-discovers VS 2022 for toolset=msvc-14.3.
    $deps = Split-Path -Parent $BoostRoot
    New-Item -ItemType Directory -Path $deps -Force | Out-Null
    Run-Native 'aria2c' @('https://archives.boost.io/release/1.84.0/source/boost_1_84_0.7z','-d',$deps,'--auto-file-renaming=false','--allow-overwrite=false')
    Run-Native '7z' @('x',(Join-Path $deps 'boost_1_84_0.7z'),"-o$deps",'-y')
    $versionHeader = Join-Path $BoostRoot 'boost\version.hpp'
    if (-not (Test-Path -LiteralPath $versionHeader -PathType Leaf) -or
        -not (Select-String -LiteralPath $versionHeader -Pattern '^#define BOOST_VERSION 108400$')) {
        throw 'Expected Boost 1.84.0 version header missing.'
    }
    Push-Location $BoostRoot
    try {
        Run-Native 'cmd.exe' @('/c','bootstrap.bat','vc143')
        Write-HagemiBoostVs2026Config $Toolchain $BoostRoot
        $jobs = [Math]::Max(1,[Math]::Min(6,[Environment]::ProcessorCount))
        foreach ($arch in @('32','64')) {
            Run-Native '.\b2.exe' @("-j$jobs",'--with-filesystem','--with-json','--with-locale',
                '--with-regex','--with-serialization','--with-system','--with-thread',
                'define=BOOST_USE_WINAPI_VERSION=0x0603','toolset=msvc-14.3','architecture=x86',
                "address-model=$arch",'variant=release','link=static','runtime-link=static',
                'threading=multi','--layout=versioned','--build-dir=build-hagemi-v143','stage')
        }
    } finally { Pop-Location }
}
