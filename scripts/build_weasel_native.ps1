# Build-only for Windows. No install or system registration.
# -Fresh archives prior native work instead of deleting it.
[CmdletBinding()]
param(
    [switch]$Fresh,
    [switch]$PreflightOnly
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

# Check all commands before archiving, downloading or applying any patch.
$Required = @('git', 'python', 'cmake', 'msbuild', 'nuget', 'pwsh', 'cmd.exe', 'aria2c', '7z', 'bash', 'cscript.exe')
$Missing = @()
foreach ($Tool in $Required) {
    if (-not (Get-Command $Tool -CommandType Application -ErrorAction SilentlyContinue)) {
        $Missing += $Tool
    }
}
if ($Missing.Count -ne 0) {
    throw ("Missing native build tools: " + ($Missing -join ', ') + 
        ". Open Developer PowerShell for VS 2022 or VS 2026; install MSVC v143, Windows SDK, CMake, Python, Git for Windows, NuGet CLI, PowerShell 7, aria2 and 7-Zip as needed. Nothing has been moved, downloaded or patched.")
}
. (Join-Path $PSScriptRoot 'native_build_environment.ps1')
$Toolchain = Get-HagemiNativeToolchain
Assert-HagemiBatchSafePath $Root
Assert-HagemiBatchSafePath $Toolchain.Root
if ($Toolchain.Major -eq 18 -and ($Root -match '[^\x20-\x7e]' -or $Toolchain.Root -match '[^\x20-\x7e]')) {
    throw 'Boost 1.84 VS 2026 setup wrappers require ASCII checkout and VS installation paths.'
}
Write-Host "Native build preflight passed: $($Toolchain.Generator), v143 $($Toolchain.Version), ATL/MFC headers and libraries."
function Run-Native {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}
$WorkspaceHelper = Join-Path $PSScriptRoot 'prepare_native_workspace.py'
if ($PreflightOnly) {
    Run-Native 'python' @($WorkspaceHelper, '--preflight-only')
    return
}
Enter-HagemiNativeToolchain $Toolchain
# Serialize builds in this Windows login session for this checkout. No lock
# file is left behind after a crash; the next run still archives partial work.
$Sha = [System.Security.Cryptography.SHA256]::Create()
try {
    $Hash = [BitConverter]::ToString($Sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Root.ToUpperInvariant()))).Replace('-', '')
} finally { $Sha.Dispose() }
$Mutex = [System.Threading.Mutex]::new($false, ('Local\HagemiNativeBuild-' + $Hash))
$Acquired = $false
try {
    try { $Acquired = $Mutex.WaitOne(0) }
    catch [System.Threading.AbandonedMutexException] { $Acquired = $true }
    if (-not $Acquired) { throw 'Another native build is running in this checkout.' }
    $WorkspaceArgs = @($WorkspaceHelper)
    if ($Fresh) { $WorkspaceArgs += '--fresh' }
    Run-Native 'python' $WorkspaceArgs
    Run-Native 'python' @((Join-Path $PSScriptRoot 'fetch_weasel.py'))
    Run-Native 'python' @((Join-Path $PSScriptRoot 'prepare_weasel_bridge.py'))
    $NativeComponents = Join-Path $Root 'build-native-components'
    . (Join-Path $PSScriptRoot 'native_fixture_policy.ps1')
    $fixtureMode = Test-HagemiNativeFixtureMode -Root $Root
    if ($fixtureMode) {
        $json = Join-Path $NativeComponents 'provider-json'
        Run-Native 'python' @((Join-Path $PSScriptRoot 'fetch_provider_json.py'), '--output-dir', $json)
        Run-Native 'cmake' @('-S', $Root, '-B', $NativeComponents, '-G', $Toolchain.Generator, '-A', 'x64', '-T', 'v143', "-DCMAKE_GENERATOR_INSTANCE=$($Toolchain.Root)", '-DHAGEMI_BUILD_TESTS=OFF',
            '-DHAGEMI_BUILD_PROVIDER_FIXTURE_WORKER=ON', '-DHAGEMI_BUILD_INSTALLER_REGISTRATION_FIXTURE=ON', "-DHAGEMI_PROVIDER_JSON_INCLUDE=$json")
    } else {
        Run-Native 'cmake' @('-S', $Root, '-B', $NativeComponents, '-G', $Toolchain.Generator, '-A', 'x64', '-T', 'v143', "-DCMAKE_GENERATOR_INSTANCE=$($Toolchain.Root)", '-DHAGEMI_BUILD_TESTS=OFF',
            '-DHAGEMI_BUILD_PROVIDER_FIXTURE_WORKER=OFF', '-DHAGEMI_BUILD_INSTALLER_REGISTRATION_FIXTURE=OFF')
    }
    Run-Native 'cmake' @('--build', $NativeComponents, '--config', 'Release', '--parallel', '2')
    $RuntimeAudit = @((Join-Path $PSScriptRoot 'verify_native_msvc_runtime.py'), '--components-dir', (Join-Path $NativeComponents 'Release'))
    if ($fixtureMode) { $RuntimeAudit += '--fixture' }
    $RuntimeEvidence = (Run-Native 'python' $RuntimeAudit | Out-String) | ConvertFrom-Json
    $ExpectedRuntimeCount = if ($fixtureMode) { 4 } else { 2 }
    if ($RuntimeEvidence.direct_and_delay_known_msvc_families_absent -isnot [bool] -or
        -not $RuntimeEvidence.direct_and_delay_known_msvc_families_absent -or
        $RuntimeEvidence.components -isnot [array] -or $RuntimeEvidence.components.Count -ne $ExpectedRuntimeCount) {
        throw 'Native runtime audit report contract mismatch'
    }
    Write-Host ($RuntimeEvidence | ConvertTo-Json -Depth 8)
    function Assert-RuntimeAuditedCopy {
        param([string]$SourceName, [string]$Destination)
        $Matched = @($RuntimeEvidence.components | Where-Object { $_.name -ceq $SourceName })
        if ($Matched.Count -ne 1 -or $Matched[0].sha256 -notmatch '^[a-f0-9]{64}    $Weasel = Join-Path $Root 'vendor\weasel' 
    Push-Location $Weasel
    try {
        Run-Native 'git' @('submodule','update','--init','--recursive')
        Copy-Item env.vs2022.bat env.bat
        $env:boost_version = '1.84.0'
        $env:BOOST_ROOT = Join-Path $Weasel 'deps\boost_1_84_0'
        $env:RELEASE_BUILD = '1'
        $DependencyHelper = Join-Path $Root 'scripts\prepare_native_dependencies.py'
        Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','boost')
        if ($Toolchain.Major -eq 18) {
            Build-HagemiBoostOnVs2026 $Toolchain $env:BOOST_ROOT
        } else {
            Run-Native 'cmd.exe' @('/c','build.bat','boost')
        }
        Assert-HagemiBoostReleaseLibraries $env:BOOST_ROOT
        # Stable WinSparkle source and pinned patch from the Weasel commit.
        Run-Native 'git' @('clone','--depth','1','--branch','v0.9.2','https://github.com/vslavik/winsparkle.git','winsparkle')
        Push-Location winsparkle
        try {
            $sha = (& git rev-parse HEAD).Trim()
            if ($LASTEXITCODE -ne 0 -or $sha -ne '9f43e81c1dfcdacd4e8f24a2503d332870ae6ab8') { throw "WinSparkle pin mismatch: $sha" }
            Run-Native 'git' @('submodule','update','--init','--recursive')
            Run-Native 'git' @('apply','..\bundled_winsparkle.patch')
            Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','winsparkle')
            Run-Native 'msbuild' @('-m','-t:Build','-p:Configuration=Release','-p:Platform=x64','-p:PlatformToolset=v143','WinSparkle.sln')
            Run-Native 'msbuild' @('-m','-t:Build','-p:Configuration=Release','-p:Platform=Win32','-p:PlatformToolset=v143','WinSparkle.sln')
        } finally { Pop-Location }
        Copy-Item winsparkle\x64\Release\WinSparkle.dll output\
        Copy-Item winsparkle\x64\Release\WinSparkle.lib lib64\
        Copy-Item winsparkle\Release\WinSparkle.dll output\Win32\
        Copy-Item winsparkle\Release\WinSparkle.lib lib\
        # Verify the exact locked x86/x64 core/deps archives before extracting;
        # never invoke upstream get-rime.ps1 (user config / running-server side effects).
        Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','rime')
        # Install the same default data package set from pinned Git objects, no mutable
        # recipe download or execution. Required files prevent build.bat fallback.
        Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','data')
        Run-Native 'cmd.exe' @('/c','build.bat','weasel')
        if (Test-Path -LiteralPath 'output\WeaselLanguageProfile.ps1') {
            throw 'Retired language-profile script unexpectedly copied during native build'
        }
        if ($fixtureMode) {
            $fixtureWorker = Join-Path $NativeComponents 'Release\hagemi_provider_fixture_worker.exe'
            $destination = Join-Path $Weasel 'output\hagemi_worker.exe'
            Copy-Item -LiteralPath $fixtureWorker -Destination $destination
            if ((Get-FileHash $fixtureWorker).Hash -ne (Get-FileHash $destination).Hash) {
                throw 'Fixture Worker copy digest mismatch'
            }
            Assert-RuntimeAuditedCopy 'hagemi_provider_fixture_worker.exe' $destination
            Write-Host 'Hosted isolated provider runtime fixture Worker selected (no live transport)'
        } else {
            Copy-Item (Join-Path $NativeComponents 'Release\hagemi_worker.exe') output\
            Assert-RuntimeAuditedCopy 'hagemi_worker.exe' (Join-Path $Weasel 'output\hagemi_worker.exe')
        }
        Copy-Item (Join-Path $NativeComponents 'Release\HagemiPreviewTestHost.exe') output\
        Copy-Item (Join-Path $NativeComponents 'Release\HagemiTsfRegistrationSmoke.exe') output\
        Copy-Item (Join-Path $NativeComponents 'Release\HagemiRegistrationTool.exe') output\
        Assert-RuntimeAuditedCopy 'HagemiRegistrationTool.exe' (Join-Path $Weasel 'output\HagemiRegistrationTool.exe')
        if ($fixtureMode) {
            Copy-Item (Join-Path $NativeComponents 'Release\HagemiRegistrationFixture.exe') output\
            Assert-RuntimeAuditedCopy 'HagemiRegistrationFixture.exe' (Join-Path $Weasel 'output\HagemiRegistrationFixture.exe')
        } elseif (Test-Path 'output\HagemiRegistrationFixture.exe') {
            throw 'Registration fixture unexpectedly present in production build'
        }
        foreach ($file in @('output\weasel.dll','output\weaselx64.dll','output\WeaselServer.exe','output\hagemi_worker.exe','output\HagemiPreviewTestHost.exe')) {
            if (!(Test-Path $file -PathType Leaf)) { throw "Expected native artifact missing: $file" }
            $info = Get-Item $file
            if ($info.Length -le 0) { throw "Empty native artifact: $file" }
            Write-Host "Built $($info.Name), $($info.Length) bytes"
        }
        Write-Host 'Native Weasel x86/x64 experimental bridge build succeeded; no system registration performed.'
    } finally { Pop-Location }
} finally {
    if ($Acquired) { $Mutex.ReleaseMutex() }
    $Mutex.Dispose()
}
) {
            throw "Missing runtime audit digest for $SourceName"
        }
        $Observed = (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash
        if ($Observed -ne $Matched[0].sha256) {
            throw "Native runtime audited copy digest mismatch: $SourceName"
        }
        Write-Host "Native runtime audited copy digest matches: $SourceName"
    }
    $Weasel = Join-Path $Root 'vendor\weasel' 
    Push-Location $Weasel
    try {
        Run-Native 'git' @('submodule','update','--init','--recursive')
        Copy-Item env.vs2022.bat env.bat
        $env:boost_version = '1.84.0'
        $env:BOOST_ROOT = Join-Path $Weasel 'deps\boost_1_84_0'
        $env:RELEASE_BUILD = '1'
        $DependencyHelper = Join-Path $Root 'scripts\prepare_native_dependencies.py'
        Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','boost')
        if ($Toolchain.Major -eq 18) {
            Build-HagemiBoostOnVs2026 $Toolchain $env:BOOST_ROOT
        } else {
            Run-Native 'cmd.exe' @('/c','build.bat','boost')
        }
        Assert-HagemiBoostReleaseLibraries $env:BOOST_ROOT
        # Stable WinSparkle source and pinned patch from the Weasel commit.
        Run-Native 'git' @('clone','--depth','1','--branch','v0.9.2','https://github.com/vslavik/winsparkle.git','winsparkle')
        Push-Location winsparkle
        try {
            $sha = (& git rev-parse HEAD).Trim()
            if ($LASTEXITCODE -ne 0 -or $sha -ne '9f43e81c1dfcdacd4e8f24a2503d332870ae6ab8') { throw "WinSparkle pin mismatch: $sha" }
            Run-Native 'git' @('submodule','update','--init','--recursive')
            Run-Native 'git' @('apply','..\bundled_winsparkle.patch')
            Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','winsparkle')
            Run-Native 'msbuild' @('-m','-t:Build','-p:Configuration=Release','-p:Platform=x64','-p:PlatformToolset=v143','WinSparkle.sln')
            Run-Native 'msbuild' @('-m','-t:Build','-p:Configuration=Release','-p:Platform=Win32','-p:PlatformToolset=v143','WinSparkle.sln')
        } finally { Pop-Location }
        Copy-Item winsparkle\x64\Release\WinSparkle.dll output\
        Copy-Item winsparkle\x64\Release\WinSparkle.lib lib64\
        Copy-Item winsparkle\Release\WinSparkle.dll output\Win32\
        Copy-Item winsparkle\Release\WinSparkle.lib lib\
        # Verify the exact locked x86/x64 core/deps archives before extracting;
        # never invoke upstream get-rime.ps1 (user config / running-server side effects).
        Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','rime')
        # Install the same default data package set from pinned Git objects, no mutable
        # recipe download or execution. Required files prevent build.bat fallback.
        Run-Native 'python' @($DependencyHelper,'--vendor-dir',$Weasel,'--stage','data')
        Run-Native 'cmd.exe' @('/c','build.bat','weasel')
        if (Test-Path -LiteralPath 'output\WeaselLanguageProfile.ps1') {
            throw 'Retired language-profile script unexpectedly copied during native build'
        }
        if ($fixtureMode) {
            $fixtureWorker = Join-Path $NativeComponents 'Release\hagemi_provider_fixture_worker.exe'
            $destination = Join-Path $Weasel 'output\hagemi_worker.exe'
            Copy-Item -LiteralPath $fixtureWorker -Destination $destination
            if ((Get-FileHash $fixtureWorker).Hash -ne (Get-FileHash $destination).Hash) {
                throw 'Fixture Worker copy digest mismatch'
            }
            Write-Host 'Hosted isolated provider runtime fixture Worker selected (no live transport)'
        } else {
            Copy-Item (Join-Path $NativeComponents 'Release\hagemi_worker.exe') output\
        }
        Copy-Item (Join-Path $NativeComponents 'Release\HagemiPreviewTestHost.exe') output\
        Copy-Item (Join-Path $NativeComponents 'Release\HagemiTsfRegistrationSmoke.exe') output\
        Copy-Item (Join-Path $NativeComponents 'Release\HagemiRegistrationTool.exe') output\
        if ($fixtureMode) {
            Copy-Item (Join-Path $NativeComponents 'Release\HagemiRegistrationFixture.exe') output\
        } elseif (Test-Path 'output\HagemiRegistrationFixture.exe') {
            throw 'Registration fixture unexpectedly present in production build'
        }
        foreach ($file in @('output\weasel.dll','output\weaselx64.dll','output\WeaselServer.exe','output\hagemi_worker.exe','output\HagemiPreviewTestHost.exe')) {
            if (!(Test-Path $file -PathType Leaf)) { throw "Expected native artifact missing: $file" }
            $info = Get-Item $file
            if ($info.Length -le 0) { throw "Empty native artifact: $file" }
            Write-Host "Built $($info.Name), $($info.Length) bytes"
        }
        Write-Host 'Native Weasel x86/x64 experimental bridge build succeeded; no system registration performed.'
    } finally { Pop-Location }
} finally {
    if ($Acquired) { $Mutex.ReleaseMutex() }
    $Mutex.Dispose()
}
