# Build-only baseline in an isolated Windows CI workspace. No install/registration.
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
function Run-Native {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}
Run-Native 'python' @((Join-Path $PSScriptRoot 'fetch_weasel.py'))
Run-Native 'python' @((Join-Path $PSScriptRoot 'prepare_weasel_bridge.py'))
$NativeComponents = Join-Path $Root 'build-native-components'
$fixtureMode = $env:GITHUB_ACTIONS -eq 'true' -and $env:RUNNER_ENVIRONMENT -eq 'github-hosted' -and
    $env:RUNNER_OS -eq 'Windows' -and $env:GITHUB_REPOSITORY -eq 'seventeenlyc/Hagemi_IME' -and
    $env:GITHUB_EVENT_NAME -eq 'pull_request' -and $env:HAGEMI_NATIVE_PROVIDER_FIXTURE -eq '1' -and
    $env:GITHUB_WORKSPACE -and $Root -eq (Resolve-Path $env:GITHUB_WORKSPACE).Path
if ($fixtureMode) {
    $json = Join-Path $NativeComponents 'provider-json'
    Run-Native 'python' @((Join-Path $PSScriptRoot 'fetch_provider_json.py'), '--output-dir', $json)
    Run-Native 'cmake' @('-S', $Root, '-B', $NativeComponents, '-DHAGEMI_BUILD_TESTS=OFF',
        '-DHAGEMI_BUILD_PROVIDER_FIXTURE_WORKER=ON', "-DHAGEMI_PROVIDER_JSON_INCLUDE=$json")
} else {
    Run-Native 'cmake' @('-S', $Root, '-B', $NativeComponents, '-DHAGEMI_BUILD_TESTS=OFF',
        '-DHAGEMI_BUILD_PROVIDER_FIXTURE_WORKER=OFF')
}
Run-Native 'cmake' @('--build', $NativeComponents, '--config', 'Release', '--parallel', '2')
$Weasel = Join-Path $Root 'vendor\weasel' 
Push-Location $Weasel
try {
    Run-Native 'git' @('submodule','update','--init','--recursive')
    Copy-Item env.vs2022.bat env.bat
    $env:boost_version = '1.84.0'
    $env:BOOST_ROOT = Join-Path $Weasel 'deps\boost_1_84_0'
    $env:RELEASE_BUILD = '1'
    Run-Native 'cmd.exe' @('/c','install_boost.bat')
    # Stable WinSparkle source and pinned patch from the Weasel commit.
    Run-Native 'git' @('clone','--depth','1','--branch','v0.9.2','https://github.com/vslavik/winsparkle.git','winsparkle')
    Push-Location winsparkle
    try {
        $sha = (& git rev-parse HEAD).Trim()
        if ($LASTEXITCODE -ne 0 -or $sha -ne '9f43e81c1dfcdacd4e8f24a2503d332870ae6ab8') { throw "WinSparkle pin mismatch: $sha" }
        Run-Native 'git' @('submodule','update','--init','--recursive')
        Run-Native 'git' @('apply','..\bundled_winsparkle.patch')
        Run-Native 'nuget' @('restore')
        Run-Native 'msbuild' @('-m','-t:Build','-p:Configuration=Release','-p:Platform=x64','WinSparkle.sln')
        Run-Native 'msbuild' @('-m','-t:Build','-p:Configuration=Release','-p:Platform=Win32','WinSparkle.sln')
    } finally { Pop-Location }
    Copy-Item winsparkle\x64\Release\WinSparkle.dll output\
    Copy-Item winsparkle\x64\Release\WinSparkle.lib lib64\
    Copy-Item winsparkle\Release\WinSparkle.dll output\Win32\
    Copy-Item winsparkle\Release\WinSparkle.lib lib\
    # Stable binary dependency version, not the nightly alias. Final distribution
    # still requires complete dependency hashes and corresponding-source review.
    Run-Native 'pwsh' @('-NoProfile','-File','get-rime.ps1','-tag','1.19.0','-use','dev')
    Run-Native 'cmd.exe' @('/c','build.bat','data')
    Run-Native 'cmd.exe' @('/c','build.bat','weasel')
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
    foreach ($file in @('output\weasel.dll','output\weaselx64.dll','output\WeaselServer.exe','output\hagemi_worker.exe','output\HagemiPreviewTestHost.exe')) {
        if (!(Test-Path $file -PathType Leaf)) { throw "Expected native artifact missing: $file" }
        $info = Get-Item $file
        Write-Host "Built $($info.Name), $($info.Length) bytes"
    }
    Write-Host 'Native Weasel x86/x64 experimental bridge build succeeded; no system registration performed.'
} finally { Pop-Location }
