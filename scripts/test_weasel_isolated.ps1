# Disposable GitHub-hosted Windows runner only. Never run on a developer PC.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
    $env:RUNNER_OS -ne 'Windows' -or $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME') {
    throw 'Refusing TSF registration outside the designated hosted Windows CI.'
}
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ($root -ne (Resolve-Path $env:GITHUB_WORKSPACE).Path) { throw 'Incorrect CI workspace' }
$output = Join-Path $root 'vendor\weasel\output'
# Verify the exact executable the TSF DLL will launch, before registration.
& python (Join-Path $root 'tests/test_provider_fixture_worker.py') (Join-Path $output 'hagemi_worker.exe')
if ($LASTEXITCODE -ne 0) { throw 'Expected real-wire offline fixture Worker was not verified' }
$legacyClsid = '{A3F4CDED-B1E9-41EE-9CA6-7B4D0DE6CB0A}'
$clsid = '{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
$checks = @(
    @{ Hive = 'ClassesRoot'; Key = "CLSID\$clsid" },
    @{ Hive = 'CurrentUser'; Key = "Software\Microsoft\CTF\TIP\$clsid" },
    @{ Hive = 'LocalMachine'; Key = "Software\Microsoft\CTF\TIP\$clsid" }
)
function Assert-KeysAbsent {
    param([object[]]$Keys)
    foreach ($view in @('Registry64','Registry32')) {
        foreach ($key in $Keys) {
            $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
                [Microsoft.Win32.RegistryHive]($key.Hive), [Microsoft.Win32.RegistryView]($view))
            try {
                $existing = $base.OpenSubKey($key.Key)
                if ($null -ne $existing) {
                    $existing.Dispose()
                    throw "Unexpected TSF registration in ${view}/$($key.Hive): $($key.Key)"
                }
            } finally { $base.Dispose() }
        }
    }
}
$legacyChecks = @(
    @{ Hive = 'ClassesRoot'; Key = "CLSID\$legacyClsid" },
    @{ Hive = 'CurrentUser'; Key = "Software\Microsoft\CTF\TIP\$legacyClsid" },
    @{ Hive = 'LocalMachine'; Key = "Software\Microsoft\CTF\TIP\$legacyClsid" }
)
function Assert-CleanRegistration {
    Assert-KeysAbsent $checks
    Assert-KeysAbsent $legacyChecks
}
function Assert-RegisteredDll {
    param([string]$View, [string]$Expected)
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
        [Microsoft.Win32.RegistryHive]::ClassesRoot, [Microsoft.Win32.RegistryView]$View)
    try {
        $key = $base.OpenSubKey("CLSID\$clsid\InprocServer32")
        if ($null -eq $key) { throw "Missing Hagemi DLL registration in $View" }
        try {
            if ([string]$key.GetValue("ThreadingModel") -cne "Apartment") {
                throw "Wrong Hagemi threading model in $View"
            }
            $path = [string]$key.GetValue('')
            if ([IO.Path]::GetFullPath($path) -ine [IO.Path]::GetFullPath($Expected)) {
                throw "Wrong Hagemi DLL registration in $View"
            }
        } finally { $key.Dispose() }
    } finally { $base.Dispose() }
}
function Run-Bounded {
    param([string]$File, [string[]]$Arguments = @(), [int]$Timeout = 45)
    if (!(Test-Path -LiteralPath $File -PathType Leaf)) { throw "Missing $File" }
    $argLine = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $p = Start-Process -FilePath $File -ArgumentList $argLine -WorkingDirectory $output -PassThru
    try {
        if (!$p.WaitForExit($Timeout * 1000)) {
            $p.Kill()
            $p.WaitForExit()
            throw "$([IO.Path]::GetFileName($File)) timed out"
        }
        return [int]$p.ExitCode
    } finally { $p.Dispose() }
}
function Require-Code {
    param([int]$Code, [string]$Label)
    if ($Code -ne 0) { throw "$Label failed with exit code $Code" }
    Write-Host "$Label PASS"
}
Assert-CleanRegistration
$setup = Join-Path $output 'WeaselSetup.exe'
if ((Run-Bounded $setup @('/u') 15) -ne 50) {
    throw 'Retired setup executable did not return ERROR_NOT_SUPPORTED'
}
Assert-CleanRegistration
Write-Host 'Compiled retired Win32 setup entrypoint PASS'
if (Test-Path -LiteralPath (Join-Path $output 'WeaselLanguageProfile.ps1')) {
    throw 'Retired upstream language-profile script must not be copied to output'
}
$sudoContent = @('// Hagemi preview: legacy elevation helper is retired.',
    'WScript.Echo("Hagemi preview: legacy elevation is unsupported.");',
    'WScript.Quit(50);') -join "`n"
if ((Get-Content -LiteralPath (Join-Path $output 'sudo.js') -Raw).Replace("`r`n", "`n").TrimEnd() -cne $sudoContent) {
    throw 'Retired elevation helper differs from inert stub'
}
if (Get-Process WeaselServer -ErrorAction SilentlyContinue) {
    throw 'Existing WeaselServer; refusing update guard test'
}
foreach ($retiredArg in @('/update','/UPDATE')) {
    if ((Run-Bounded (Join-Path $output 'WeaselServer.exe') @($retiredArg) 15) -ne 50) {
        throw "Retired update command did not return ERROR_NOT_SUPPORTED: $retiredArg"
    }
}
Assert-CleanRegistration
Write-Host 'Checked helper output and retired quoted update commands PASS'
$reg64 = Join-Path $env:WINDIR 'System32\regsvr32.exe'
$reg32 = Join-Path $env:WINDIR 'SysWOW64\regsvr32.exe'
$dll64 = Join-Path $output 'weaselx64.dll'
$dll32 = Join-Path $output 'weasel.dll'
$smoke = Join-Path $output 'HagemiTsfRegistrationSmoke.exe'
$testHost = Join-Path $output 'HagemiPreviewTestHost.exe'
$attempt64 = $false
$attempt32 = $false
# This phase only tests registration and the scope predicate, does not enable
# the preview Worker or launch WeaselServer/WinSparkle/network providers.
$env:TEXTSERVICE_PROFILE = 'hans'
$env:HAGEMI_NATIVE_ASSOCIATION_HOST = '0'
        $env:HAGEMI_LOCAL_MOCK_PREVIEW = '0'
try {
    $attempt64 = $true
    Require-Code (Run-Bounded $reg64 @('/s', $dll64)) 'x64 regsvr32 registration'
    $attempt32 = $true
    Require-Code (Run-Bounded $reg32 @('/s', $dll32)) 'x86 regsvr32 registration'
    Assert-RegisteredDll 'Registry64' $dll64
    Assert-RegisteredDll 'Registry32' $dll32
    Assert-KeysAbsent $legacyChecks
    Write-Host 'Hagemi dual-view paths and original Weasel registration absence PASS'
    # Profile catalog convergence may lag the registration process. Read back
    # from fresh processes with a bounded retry; never accept mere regsvr32 exit.
    $profileCode = -1
    for ($attempt = 0; $attempt -lt 10; $attempt++) {
        & $smoke
        $profileCode = $LASTEXITCODE
        if ($profileCode -eq 0) { break }
        if ($profileCode -ne 3) { break }
        Start-Sleep -Milliseconds 500
    }
    if ($profileCode -eq 0) {
        Write-Host 'Native registered class and profile (x64 COM) PASS'
    } else {
        Write-Warning "Native class/profile probe failed with $profileCode; running independent scope probe for diagnosis."
    }
    # The test host uses two empty owned edit controls and the same compiled
    # predicate as the bridge; it does not inject or read any real input.
    if (![Environment]::UserInteractive) {
        throw 'Scope test unavailable: hosted Windows session is not interactive; registration alone is not runtime acceptance.'
    }
    $tracePath = Join-Path $output 'hagemi_scope_smoke.trace'
    if (Test-Path $tracePath) { throw 'Unexpected pre-existing test trace' }
    try {
        $scopeResult = Run-Bounded $testHost @('--scope-smoke')
    } finally {
        if (Test-Path $tracePath) { Get-Content -LiteralPath $tracePath | Write-Host }
    }
    switch ($scopeResult) {
        0 { Write-Host 'Synthetic real TSF scope probe PASS: chat allows; password Edit pre-context gate, password InputScope read-lock and default refuse.' }
        1 { throw 'Synthetic host InputScope/window setup failed.' }
        2 { throw 'Synthetic host TSF ThreadMgr activation failed.' }
        3 { throw 'Synthetic host did not establish positive chat context; scope acceptance not proven.' }
        4 { throw 'Synthetic host did not establish password Edit style rejection.' }
        5 { throw 'Synthetic host did not establish default/unknown rejection.' }
        6 { throw 'Synthetic host did not establish password InputScope read-lock rejection.' }
        default { throw "Synthetic scope probe failed with $scopeResult." }
    }
    Require-Code $profileCode 'Native registered class and profile (x64 COM)'
    # Separate end-to-end stage. Only generated pinyin and local dictionary
    # entries are used; the server uses a dedicated disposable user directory.
    $fixtureRoot = Join-Path $output 'hagemi-test-user'
    $fixture = Join-Path $fixtureRoot 'HagemiIME\Rime'
    $fixtureShared = Join-Path $output 'hagemi-test-shared'
    $serverPath = Join-Path $output 'WeaselServer.exe'
    if ((Test-Path $fixtureRoot) -or (Test-Path $fixtureShared) -or (Get-Process WeaselServer -ErrorAction SilentlyContinue)) {
        throw 'Existing E2E fixture or server; refusing to alter it.'
    }
    foreach ($name in @('hagemi_e2e_host.trace','hagemi_e2e_bridge.trace','hagemi_e2e_server.trace')) {
        if (Test-Path (Join-Path $output $name)) { throw 'Existing E2E trace' }
    }
    New-Item -ItemType Directory -Path $fixture,$fixtureShared -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $output 'data\weasel.yaml') -Destination (Join-Path $fixtureShared 'weasel.yaml')
    @'
config_version: '1'
schema_list:
  - schema: hagemi_smoke
menu:
  page_size: 5
'@ | Set-Content -LiteralPath (Join-Path $fixtureShared 'default.yaml') -Encoding utf8
    @'
patch:
  schema_list:
    - schema: hagemi_smoke
'@ | Set-Content -LiteralPath (Join-Path $fixture 'default.custom.yaml') -Encoding utf8
    @'
schema:
  schema_id: hagemi_smoke
  name: Hagemi synthetic acceptance
  version: "1"
style:
  inline_preedit: true
  preedit_type: composition
switches:
  - name: ascii_mode
    reset: 0
    states: [ Chinese, ASCII ]
engine:
  processors: [ ascii_composer, recognizer, key_binder, speller, selector, navigator, express_editor ]
  segmentors: [ ascii_segmentor, abc_segmentor, fallback_segmentor ]
  translators: [ table_translator ]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
translator:
  dictionary: hagemi_smoke
  enable_user_dict: false
  enable_sentence: false
'@ | Set-Content -LiteralPath (Join-Path $fixtureShared 'hagemi_smoke.schema.yaml') -Encoding utf8
    @'
---
name: hagemi_smoke
version: "1"
sort: original
...
嗯	n	80
你	ni	100
尼	ni	90
'@ | Set-Content -LiteralPath (Join-Path $fixtureShared 'hagemi_smoke.dict.yaml') -Encoding utf8
    @'
patch:
  style/inline_preedit: true
  style/preedit_type: composition
  style/vertical_auto_reverse: false
  style/click_to_capture: false
  style/layout/min_width: 260
'@ | Set-Content -LiteralPath (Join-Path $fixture 'weasel.custom.yaml') -Encoding utf8
    # Prevent updater initialization entirely in this hosted-only server mode.
    $env:HAGEMI_SYNTHETIC_E2E = '1'
    $env:HAGEMI_LOCAL_MOCK_PREVIEW = '1'
    $env:HAGEMI_NATIVE_ASSOCIATION_HOST = '0'
    $server = $null
    try {
        $server = Start-Process -FilePath $serverPath -WorkingDirectory $output -PassThru
        $readyFile = Join-Path $output 'hagemi_e2e_server.trace'
        $ready = $false
        for ($i = 0; $i -lt 60; $i++) {
            if ($server.HasExited) { throw "Synthetic local server exited: $($server.ExitCode)" }
            if ((Test-Path $readyFile) -and ((Get-Content -LiteralPath $readyFile -Raw) -match 'server Rime initialized')) { $ready = $true; break }
            Start-Sleep -Milliseconds 250
        }
        if (!$ready) { throw 'Synthetic local server never reached Rime readiness' }
        # The real server, not a lock fixture executable, must hold Byte 1
        # throughout Rime use and must no longer own the admission byte.
        $gatePath = Join-Path $fixtureRoot 'HagemiIME\.hagemi-runtime-gate-v1.lock'
        $lockProbe = [IO.File]::Open($gatePath,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::ReadWrite)
        try {
            if ($lockProbe.Length -ne 0) { throw 'Runtime gate is not zero-byte' }
            $lockProbe.Lock(0,1)
            try {
                $resourceBusy = $false
                try { $lockProbe.Lock(1,1); $lockProbe.Unlock(1,1) }
                catch [IO.IOException] {
                    if (($_.Exception.HResult -band 0xffff) -ne 33) { throw }
                    $resourceBusy = $true
                }
                if (!$resourceBusy) { throw 'Real Rime service did not retain resource lease' }
            } finally { $lockProbe.Unlock(0,1) }
        } finally { $lockProbe.Dispose() }
        Write-Host 'Actual synthetic Rime service retains resource lease, admission released PASS'

        $e2eResult = Run-Bounded $testHost @('--e2e-smoke') 45
        Require-Code $e2eResult 'Synthetic actual TSF/Rime/Worker/D2D data path'
        Require-Code (Run-Bounded $testHost @('--selection-smoke') 45) 'Legacy subprocess explicit AI row'
        Require-Code (Run-Bounded $testHost @('--hotkey-smoke') 45) 'Legacy subprocess Alt+1 and no replay'
        # Preserve the legacy subprocess baseline above. Then exercise
        # the hosted TSF timed host through an authenticated actual fixture
        # Worker child. The legacy and production entry contracts stay put.
        $pipeWorker = Join-Path $output 'hagemi_worker.exe'
        $pipeArgs = @('--native-association-fixture-pipe','invalid','1')
        if ((Run-Bounded $pipeWorker $pipeArgs 15) -ne 65) { throw 'Fixture pipe accepted absent hosted mode' }
        $env:HAGEMI_NATIVE_ASSOCIATION_HOST = '1'
        if ((Run-Bounded $pipeWorker $pipeArgs 15) -ne 65) { throw 'Fixture pipe accepted invalid inherited handle' }
        $bridgeTrace = Join-Path $output 'hagemi_e2e_bridge.trace'
        function Count-AuthenticatedFixtureChild {
            if (!(Test-Path -LiteralPath $bridgeTrace -PathType Leaf)) { return 0 }
            return @(Select-String -LiteralPath $bridgeTrace -SimpleMatch 'modern native association authenticated child completed').Count
        }
        $priorPipe = Count-AuthenticatedFixtureChild
        $modernResult = Run-Bounded $testHost @('--e2e-smoke') 45
        Require-Code $modernResult 'Synthetic timed association host, real TSF focus and password revocation'
        if ((Count-AuthenticatedFixtureChild) -le $priorPipe) { throw 'No authenticated child in focus scenario' }
        $priorPipe = Count-AuthenticatedFixtureChild
        # Fresh process/text store: do not conflate password cancellation
        # with the separate explicit AI selection transaction.
        $selectionResult = Run-Bounded $testHost @('--selection-smoke') 45
        Require-Code $selectionResult 'Synthetic explicit AI candidate and subsequent native selection'
        if ((Count-AuthenticatedFixtureChild) -le $priorPipe) { throw 'No authenticated child in selection scenario' }
        $priorPipe = Count-AuthenticatedFixtureChild
        $hotkeyResult = Run-Bounded $testHost @('--hotkey-smoke') 45
        Require-Code $hotkeyResult 'Synthetic TSF preserved Alt+1 command and no replay'
        if ((Count-AuthenticatedFixtureChild) -le $priorPipe) { throw 'No authenticated child in hotkey scenario' }
        if (@(Get-ChildItem -LiteralPath $output -Directory -Filter 'hagemi-native-association-*' -Force -ErrorAction Stop).Count) {
            throw 'Modern native association left an isolated settings directory'
        }
        Write-Host 'Actual authenticated fixture Worker child in all three native TSF scenarios PASS'
        Write-Host 'Actual native timed association display, focus revocation and one-use edit-lock selection PASS'
    } finally {
        foreach ($name in @('hagemi_e2e_host.trace','hagemi_e2e_bridge.trace','hagemi_e2e_server.trace')) {
            $file = Join-Path $output $name
            if (Test-Path $file) { Get-Content -LiteralPath $file | Write-Host }
        }
        if ($null -ne $server) {
            try {
                if (!$server.HasExited) {
                    # The process is an exclusively owned disposable server.
                    # Do not start a second copy to shut it down; a quoted /q
                    # could be misparsed by the upstream raw WinMain parser.
                    $server.Kill(); $server.WaitForExit()
                }
            } finally {
                if (!$server.HasExited) { $server.Kill(); $server.WaitForExit() }
                $server.Dispose()
            }
        }
        $env:HAGEMI_NATIVE_ASSOCIATION_HOST = '0'
        $env:HAGEMI_LOCAL_MOCK_PREVIEW = '0'
        $env:HAGEMI_SYNTHETIC_E2E = '0'
    }
    $gatePath = Join-Path $fixtureRoot 'HagemiIME\.hagemi-runtime-gate-v1.lock'
    $releasedProbe = [IO.File]::Open($gatePath,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::ReadWrite)
    try { $releasedProbe.Lock(0,2); $releasedProbe.Unlock(0,2) }
    finally { $releasedProbe.Dispose() }
    Write-Host 'Actual synthetic Rime service exit released both gate slots PASS'
} finally {
    # Always attempt both reversals if registration was attempted, even on a
    # test failure. Never remove unrelated registry paths.
    $cleanupFailed = $false
    if ($attempt32) {
        try { Require-Code (Run-Bounded $reg32 @('/u','/s',$dll32)) 'x86 unregister' }
        catch { Write-Warning $_; $cleanupFailed = $true }
    }
    if ($attempt64) {
        try { Require-Code (Run-Bounded $reg64 @('/u','/s',$dll64)) 'x64 unregister' }
        catch { Write-Warning $_; $cleanupFailed = $true }
    }
    & $smoke --absent
    if ($LASTEXITCODE -ne 0) { $cleanupFailed = $true }
    Assert-CleanRegistration
    if ($cleanupFailed) { throw 'TSF cleanup validation failed; runner remains disposable.' }
}

# Independent native installer registration transaction. Runs only after the
# prior isolated TSF test returned to a clean registration state.
Assert-CleanRegistration
$installFixture = Join-Path $env:RUNNER_TEMP ('hagemi-registration-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $installFixture | Out-Null
$fixtureExe = Join-Path $installFixture 'HagemiRegistrationFixture.exe'
$prodExe = Join-Path $installFixture 'HagemiRegistrationTool.exe'
$abi64 = Join-Path $installFixture 'x64'
$abi32 = Join-Path $installFixture 'x86'
New-Item -ItemType Directory -Path $abi64,$abi32 | Out-Null
$renamed64 = Join-Path $abi64 'HagemiIMEx64.dll'
$renamed32 = Join-Path $abi32 'HagemiIME.dll'
# Preserve the native preview's architecture-specific dependency layout.
foreach ($dep in @('rime.dll','WinSparkle.dll')) {
    Copy-Item -LiteralPath (Join-Path $output $dep) -Destination $abi64
    Copy-Item -LiteralPath (Join-Path (Join-Path $output 'Win32') $dep) -Destination $abi32
}
function Run-RegistrationFixture {
    param([string]$File,[string[]]$Arguments,[int]$Timeout=45)
    $outFile = Join-Path $installFixture 'fixture-stdout.txt'
    $errFile = Join-Path $installFixture 'fixture-stderr.txt'
    $p = Start-Process -FilePath $File -ArgumentList (($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' ') -WorkingDirectory $installFixture -RedirectStandardOutput $outFile -RedirectStandardError $errFile -PassThru
    try {
        if (!$p.WaitForExit($Timeout*1000)) { $p.Kill(); $p.WaitForExit(); throw 'Registration helper timed out' }
        $p.WaitForExit()
        Get-Content -LiteralPath $outFile | Write-Host
        Get-Content -LiteralPath $errFile | Write-Host
        return [int]$p.ExitCode
    } finally { $p.Dispose() }
}
Copy-Item -LiteralPath (Join-Path $output 'HagemiRegistrationFixture.exe') -Destination $fixtureExe
Copy-Item -LiteralPath (Join-Path $output 'HagemiRegistrationTool.exe') -Destination $prodExe
Copy-Item -LiteralPath $dll64 -Destination $renamed64
Copy-Item -LiteralPath $dll32 -Destination $renamed32
# Production mutation is not yet enabled and the test-only helper is gated.
$env:HAGEMI_NATIVE_ASSOCIATION_HOST = '0'
        $env:HAGEMI_LOCAL_MOCK_PREVIEW = '0'
if ((Run-RegistrationFixture $fixtureExe @('register')) -ne 65) { throw 'Fixture guard failed' }
if ((Run-RegistrationFixture $fixtureExe @('observe-active')) -ne 65) { throw 'Active observer fixture guard failed' }
if ((Run-RegistrationFixture $fixtureExe @('observe-first-run')) -ne 65) { throw 'First-run observer fixture guard failed' }
foreach ($verb in @('observe-active','observe-first-run','register-active','unregister-active')) {
    if ((Run-RegistrationFixture $prodExe @($verb)) -ne 64) { throw "Production active fixture verb accepted: $verb" }
}
foreach ($verb in @('register','unregister')) {
    if ((Run-RegistrationFixture $prodExe @($verb)) -ne 65 -or
        !(Select-String -LiteralPath (Join-Path $installFixture 'fixture-stderr.txt') -SimpleMatch 'production registration mutation disabled' -Quiet)) {
        throw "Production mutation guard failed for $verb"
    }
}
Assert-CleanRegistration
function Assert-ActiveObservation {
    param([string]$Expected64,[string]$Expected86,[string]$ExpectedProfile,[int]$ExpectedCode)
    $rc = Run-RegistrationFixture $fixtureExe @('observe-active')
    if ($rc -ne $ExpectedCode) { throw "Active registration observer returned $rc instead of $ExpectedCode" }
    $observed = Get-Content -LiteralPath (Join-Path $installFixture 'fixture-stdout.txt') -Raw | ConvertFrom-Json
    if ($observed.x64 -ne $Expected64 -or $observed.x86 -ne $Expected86 -or $observed.profile -ne $ExpectedProfile) {
        throw 'Unexpected active registry observation'
    }
    Write-Host "Active registry observation $Expected64/$Expected86/$ExpectedProfile PASS"
}
# Create only a new leaf. RegCreateKeyEx reports if an existing registry
# key was merely opened; such a key must never be written or cleaned up.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;
public static class HagemiFixtureNewRegistryKey {
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
    private static extern int RegCreateKeyExW(SafeRegistryHandle parent, string path, uint reserved,
        string className, uint options, uint access, IntPtr security, out IntPtr result, out uint disposition);
    public static RegistryKey CreateNew(RegistryKey parent, string path, RegistryView view) {
        IntPtr result;
        uint disposition;
        uint viewFlag = view == RegistryView.Registry64 ? 0x100u : 0x200u;
        int status = RegCreateKeyExW(parent.Handle, path, 0, null, 0, 0x2001fu | viewFlag,
            IntPtr.Zero, out result, out disposition);
        if (status != 0) throw new System.ComponentModel.Win32Exception(status);
        var handle = new SafeRegistryHandle(result, true);
        if (disposition != 1) { handle.Dispose(); return null; }
        try { return RegistryKey.FromHandle(handle, view); }
        catch { handle.Dispose(); throw; }
    }
}
'@
function Test-OwnedObserverShadow {
    param([Microsoft.Win32.RegistryKey]$Key,[string]$Marker,[string]$Token)
    if ($null -eq $Key -or $Key.SubKeyCount -ne 0 -or $Key.ValueCount -ne 1) { return $false }
    if ($Key.GetValueNames()[0] -cne $Marker) { return $false }
    return ($Key.GetValueKind($Marker) -eq [Microsoft.Win32.RegistryValueKind]::String -and
        $Key.GetValue($Marker,$null,[Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames) -ceq $Token)
}
function Assert-ActiveUserShadowRefused {
    param([string]$View,[string]$Kind)
    Assert-CleanRegistration
    $user = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser,[Microsoft.Win32.RegistryView]$View)
    $shadowPath = if ($Kind -eq 'COM') { "Software\Classes\CLSID\$clsid" } else { "Software\Microsoft\CTF\TIP\$clsid" }
    $marker = 'HagemiObserverFixtureSentinel'
    $token = [guid]::NewGuid().ToString('N')
    $created = $false
    try {
        $prior = $user.OpenSubKey($shadowPath)
        if ($null -ne $prior) { $prior.Dispose(); throw 'User shadow already existed' }
        $key = [HagemiFixtureNewRegistryKey]::CreateNew($user,$shadowPath,[Microsoft.Win32.RegistryView]$View)
        if ($null -eq $key) { throw 'User shadow creation raced with another key' }
        try {
            $key.SetValue($marker,$token,[Microsoft.Win32.RegistryValueKind]::String)
            $created = $true
            $collision = [HagemiFixtureNewRegistryKey]::CreateNew($user,$shadowPath,[Microsoft.Win32.RegistryView]$View)
            if ($null -ne $collision) { $collision.Dispose(); throw 'Existing user shadow was accepted as new' }
            if (!(Test-OwnedObserverShadow $key $marker $token)) { throw 'Existing marker changed after rejected creation' }
            # Same textual contents with a different kind must not qualify for cleanup.
            $key.SetValue($marker,$token,[Microsoft.Win32.RegistryValueKind]::ExpandString)
            if (Test-OwnedObserverShadow $key $marker $token) { throw 'Wrong marker kind accepted for cleanup' }
            $key.SetValue($marker,$token,[Microsoft.Win32.RegistryValueKind]::String)
            if (!(Test-OwnedObserverShadow $key $marker $token)) { throw 'Expected marker not restored' }
        } finally { $key.Dispose() }
        $code = Run-RegistrationFixture $fixtureExe @('observe-active')
        if ($code -ne 66) { throw 'Active observer accepted a user shadow' }
        $observed = Get-Content -LiteralPath (Join-Path $installFixture 'fixture-stdout.txt') -Raw | ConvertFrom-Json
        if ($Kind -eq 'COM') {
            $selected = if ($View -eq 'Registry64') { $observed.x64 } else { $observed.x86 }
            if ($selected -ne 'foreign' -or $observed.profile -ne 'absent') { throw 'COM shadow not recognized' }
        } elseif ($observed.x64 -ne 'absent' -or $observed.x86 -ne 'absent' -or $observed.profile -ne 'unknown') {
            throw 'TIP shadow not recognized'
        }
        if ((Run-RegistrationFixture $fixtureExe @('register-active') 120) -ne 67 -or
            !(Select-String -LiteralPath (Join-Path $installFixture 'fixture-stdout.txt') -SimpleMatch '"refused"' -Quiet)) {
            throw 'Active registration did not refuse the user shadow'
        }
        $key = $user.OpenSubKey($shadowPath)
        if ($null -eq $key) { throw 'User shadow was removed' }
        try { if (!(Test-OwnedObserverShadow $key $marker $token)) { throw 'User shadow was changed' } }
        finally { $key.Dispose() }
        Write-Host "Active registry observer $Kind $View user shadow refusal PASS"
    } finally {
        try {
            if ($created) {
                $key = $user.OpenSubKey($shadowPath)
                if ($null -ne $key) {
                    try { $owned = Test-OwnedObserverShadow $key $marker $token }
                    finally { $key.Dispose() }
                    if ($owned) { $user.DeleteSubKey($shadowPath,$false) }
                    else { throw 'Unexpected user shadow state; leave for runner disposal' }
                }
            }
        } finally { $user.Dispose() }
    }
    Assert-CleanRegistration
}

function Assert-FirstRunObservation {
    param([string]$Expected,[int]$Code)
    $actual=Run-RegistrationFixture $fixtureExe @('observe-first-run')
    $out=(Get-Content -LiteralPath (Join-Path $installFixture 'fixture-stdout.txt') -Raw).Trim()
    if($actual -ne $Code -or $out -cne $Expected){throw "Unexpected ordinary first-run registration state: $out ($actual)"}
}
function Test-FirstRunProfileGuard {
    Assert-FirstRunObservation 'registered_no_override' 0
    $base=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser,[Microsoft.Win32.RegistryView]::Registry64)
    $path="Software\Microsoft\CTF\TIP\$clsid"
    $profileId='{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
    $root=$null;$langs=$null;$language=$null;$leaf=$null
    try{
        $root=[HagemiFixtureNewRegistryKey]::CreateNew($base,$path,[Microsoft.Win32.RegistryView]::Registry64)
        if($null -eq $root){throw 'Product current-user root was not new'}
        $langs=$root.CreateSubKey('LanguageProfile')
        $language=$langs.CreateSubKey('0x00000804')
        $leaf=$language.CreateSubKey($profileId)
        $leaf.SetValue('Enable',0,[Microsoft.Win32.RegistryValueKind]::DWord)
        Assert-FirstRunObservation 'registered_disabled' 0
        Assert-ActiveObservation 'owned' 'owned' 'unknown' 66
        $leaf.SetValue('Enable',1,[Microsoft.Win32.RegistryValueKind]::DWord)
        Assert-FirstRunObservation 'unknown' 66
        $leaf.SetValue('Enable','0',[Microsoft.Win32.RegistryValueKind]::String)
        Assert-FirstRunObservation 'unknown' 66
        $leaf.SetValue('Enable',0,[Microsoft.Win32.RegistryValueKind]::DWord)
        $leaf.SetValue('Unexpected',0,[Microsoft.Win32.RegistryValueKind]::DWord)
        try{Assert-FirstRunObservation 'unknown' 66}finally{$leaf.DeleteValue('Unexpected',$false)}
        $extra=$leaf.CreateSubKey('Unexpected')
        $extra.Dispose()
        try{Assert-FirstRunObservation 'unknown' 66}finally{$leaf.DeleteSubKey('Unexpected',$false)}
        Assert-FirstRunObservation 'registered_disabled' 0
        # Current-user COM shadow is never accepted, even with a legitimate TIP.
        $shadowPath="Software\Classes\CLSID\$clsid"
        $shadow=[HagemiFixtureNewRegistryKey]::CreateNew($base,$shadowPath,[Microsoft.Win32.RegistryView]::Registry64)
        if($null -eq $shadow){throw 'Product COM shadow not new'}
        try{Assert-FirstRunObservation 'unknown' 66}
        finally{
            $ownedEmpty=$shadow.SubKeyCount -eq 0 -and $shadow.ValueCount -eq 0
            $shadow.Dispose()
            if(-not $ownedEmpty){throw 'Unexpected COM shadow mutation; preserve fixture'}
            $base.DeleteSubKey($shadowPath,$false)
        }
        Assert-FirstRunObservation 'registered_disabled' 0
    }finally{
        # Delete only the newly created four-node fixture in reverse order;
        # never erase an unexpected key or any other input method state.
        if($null -ne $leaf){
            $owned=$leaf.SubKeyCount -eq 0 -and $leaf.ValueCount -eq 1 -and
                $leaf.GetValueKind('Enable') -eq [Microsoft.Win32.RegistryValueKind]::DWord -and $leaf.GetValue('Enable') -ceq 0
            $leaf.Dispose()
            if(-not $owned){throw 'Unexpected profile leaf; preserve fixture'}
            $language.DeleteSubKey($profileId,$false)
        }
        if($null -ne $language){$owned=$language.SubKeyCount -eq 0 -and $language.ValueCount -eq 0;$language.Dispose();if(-not $owned){throw 'Unexpected language fixture state'};$langs.DeleteSubKey('0x00000804',$false)}
        if($null -ne $langs){$owned=$langs.SubKeyCount -eq 0 -and $langs.ValueCount -eq 0;$langs.Dispose();if(-not $owned){throw 'Unexpected language root fixture state'};$root.DeleteSubKey('LanguageProfile',$false)}
        if($null -ne $root){$owned=$root.SubKeyCount -eq 0 -and $root.ValueCount -eq 0;$root.Dispose();if(-not $owned){throw 'Unexpected product TIP root fixture state'};$base.DeleteSubKey($path,$false)}
        $base.Dispose()
    }
    Assert-FirstRunObservation 'registered_no_override' 0
    Assert-ActiveObservation 'owned' 'owned' 'owned' 0
    Write-Host 'First-run product profile exact disabled shape, malformed negatives and strict privileged refusal PASS'
}

$env:HAGEMI_LOCAL_MOCK_PREVIEW = '1'
try {
    Require-Code (Run-RegistrationFixture $fixtureExe @('status')) 'Initial clean registration status'
    $activeSlot = Join-Path $installFixture 'active'
    if (Test-Path -LiteralPath $activeSlot) { throw 'Active slot unexpectedly present' }
    Assert-ActiveObservation 'absent' 'absent' 'absent' 0
    $env:HAGEMI_REG_FIXTURE_FAIL_X86 = '1'
    $rc = Run-RegistrationFixture $fixtureExe @('register') 120
    $env:HAGEMI_REG_FIXTURE_FAIL_X86 = '0'
    if ($rc -ne 67 -or !(Select-String -LiteralPath (Join-Path $installFixture 'fixture-stderr.txt') -SimpleMatch 'fixture controlled x86 failure after x64 owned readback' -Quiet) -or !(Select-String -LiteralPath (Join-Path $installFixture 'fixture-stdout.txt') -SimpleMatch '"failed_restored"' -Quiet)) {
        throw "Expected controlled second-architecture failure with verified rollback, got $rc"
    }
    Assert-CleanRegistration
    Require-Code (Run-Bounded $smoke @('--absent')) 'Failed fresh registration rollback'
    Require-Code (Run-RegistrationFixture $fixtureExe @('register') 120) 'Paired registration transaction'
    Assert-RegisteredDll 'Registry64' $renamed64
    Assert-RegisteredDll 'Registry32' $renamed32
    Assert-ActiveObservation 'foreign' 'foreign' 'owned' 66
    # A synthetic extra profile must not allow shared TIP deletion.
    $machine = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]::Registry64)
    $extraPath = "Software\Microsoft\CTF\TIP\$clsid\LanguageProfile\0x00000409"
    try {
        $existing = $machine.OpenSubKey($extraPath)
        if ($null -ne $existing) { $existing.Dispose(); throw 'Extra profile sentinel already exists' }
        $extra = $machine.CreateSubKey($extraPath)
        $extra.Dispose()
        try {
            Assert-ActiveObservation 'foreign' 'foreign' 'unknown' 66
            if ((Run-RegistrationFixture $fixtureExe @('unregister')) -ne 67) { throw 'Unexpected profile did not refuse unregistration' }
            $extra = $machine.OpenSubKey($extraPath)
            if ($null -eq $extra) { throw 'Unexpected profile was deleted' }
            $extra.Dispose()
            Assert-RegisteredDll 'Registry64' $renamed64
            Assert-RegisteredDll 'Registry32' $renamed32
        } finally { $machine.DeleteSubKey($extraPath,$false) }
    } finally { $machine.Dispose() }
    Require-Code (Run-Bounded $smoke @()) 'Exact profile and COM class after paired registration'
    Require-Code (Run-RegistrationFixture $fixtureExe @('register') 120) 'Registration idempotence'
    Require-Code (Run-RegistrationFixture $fixtureExe @('status')) 'Owned registration readback'
    Require-Code (Run-RegistrationFixture $fixtureExe @('unregister') 120) 'Paired unregistration transaction'
    Require-Code (Run-RegistrationFixture $fixtureExe @('unregister')) 'Unregistration idempotence'
    Assert-CleanRegistration
    Require-Code (Run-Bounded $smoke @('--absent')) 'Product class absent after paired unregistration'
    # Only after verified absence, place the already built fixture payload in
    # the fixed active slot. No production path or real user data is touched.
    New-Item -ItemType Directory -Path $activeSlot | Out-Null
    Move-Item -LiteralPath $abi64 -Destination $activeSlot
    Move-Item -LiteralPath $abi32 -Destination $activeSlot
    $active64 = Join-Path $activeSlot 'x64\HagemiIMEx64.dll'
    $active32 = Join-Path $activeSlot 'x86\HagemiIME.dll'
    Assert-ActiveObservation 'absent' 'absent' 'absent' 0
    foreach ($view in @('Registry64','Registry32')) {
        foreach ($kind in @('COM','TIP')) { Assert-ActiveUserShadowRefused $view $kind }
    }
    Require-Code (Run-RegistrationFixture $fixtureExe @('register-active') 120) 'Active slot paired registration fixture'
    Assert-RegisteredDll 'Registry64' $active64
    Assert-RegisteredDll 'Registry32' $active32
    Assert-ActiveObservation 'owned' 'owned' 'owned' 0
    Test-FirstRunProfileGuard
    Require-Code (Run-RegistrationFixture $fixtureExe @('unregister-active') 120) 'Active slot paired unregistration fixture'
    Assert-CleanRegistration
    Assert-ActiveObservation 'absent' 'absent' 'absent' 0
    Require-Code (Run-Bounded $smoke @('--absent')) 'Active slot final product class absent'
} finally {
    # Read-only evidence limited to product-specific registry keys on this
    # disposable hosted runner; print key paths and value names, not data.
    function Show-FixtureTipTree {
        param([Microsoft.Win32.RegistryKey]$Key,[int]$Depth=0)
        if ($Depth -gt 4) { return }
        Write-Host "fixture TIP key $($Key.Name) value names: $($Key.GetValueNames() -join ',')"
        foreach ($sub in ($Key.GetSubKeyNames() | Select-Object -First 32)) {
            $child=$Key.OpenSubKey($sub)
            if ($null -ne $child) {
                try { Show-FixtureTipTree $child ($Depth+1) } finally { $child.Dispose() }
            }
        }
    }
    foreach ($hive in @('LocalMachine','CurrentUser')) {
        foreach ($view in @('Registry64','Registry32')) {
            $base=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]$hive,[Microsoft.Win32.RegistryView]$view)
            try {
                $tip=$base.OpenSubKey("Software\Microsoft\CTF\TIP\$clsid")
                if ($null -ne $tip) {
                    try { Write-Host "fixture TIP tree $hive/$view"; Show-FixtureTipTree $tip } finally { $tip.Dispose() }
                }
            } finally { $base.Dispose() }
        }
    }
    # This job runs on a disposable hosted Windows runner. Do not issue
    # raw unregistration commands against ambiguous/partially restored state.
    # Leave the evidence intact; runner disposal owns emergency cleanup.
    $env:HAGEMI_REG_FIXTURE_FAIL_X86 = '0'
    $env:HAGEMI_NATIVE_ASSOCIATION_HOST = '0'
        $env:HAGEMI_LOCAL_MOCK_PREVIEW = '0'
    Assert-CleanRegistration
}
