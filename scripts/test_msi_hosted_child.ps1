# Hosted-only standard-user child script for verifying MSI HagemiIME-Launcher.exe
# and user dictionary preservation across install, upgrade, and uninstall.
param(
    [Parameter(Mandatory = $true)][ValidateSet('first-run', 'verify-upgrade', 'verify-sentinel')][string]$Mode,
    [Parameter(Mandatory = $true)][string]$SentinelValue
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
try {
    if (([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Child script must run as non-administrator standard user'
    }
} finally { $identity.Dispose() }

$roaming = [Environment]::GetFolderPath('ApplicationData')
$rimeDir = Join-Path $roaming 'HagemiIME\Rime'
$sentinel = Join-Path $rimeDir 'user_sentinel.txt'
$launcher = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME\x64\HagemiIME-Launcher.exe'

function Invoke-Launcher([string[]]$ArgList, [int]$ExpectedExit = 0) {
    $psi = [Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $launcher
    $psi.Arguments = ($ArgList -join ' ')
    $psi.WorkingDirectory = Split-Path -Parent $launcher
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($psi)
    try {
        $stdout = $p.StandardOutput.ReadToEnd()
        $stderr = $p.StandardError.ReadToEnd()
        if (-not $p.WaitForExit(120000)) {
            $p.Kill()
            $p.WaitForExit()
            throw "Launcher timeout for args: $($psi.Arguments)"
        }
        if ($p.ExitCode -ne $ExpectedExit) {
            throw "Launcher ($($psi.Arguments)) exited $($p.ExitCode), expected $ExpectedExit; stdout=$stdout; stderr=$stderr"
        }
        return $stdout
    } finally { $p.Dispose() }
}

if ($Mode -eq 'first-run') {
    New-Item -ItemType Directory -Path $rimeDir -Force | Out-Null
    [IO.File]::WriteAllText($sentinel, $SentinelValue, [Text.UTF8Encoding]::new($false))

    # 1. Initial first-run: seed missing defaults, deploy, enable TIP, start server
    [void](Invoke-Launcher @('--first-run', '--quiet') 0)
    if ([IO.File]::ReadAllText($sentinel, [Text.UTF8Encoding]::new($false)) -cne $SentinelValue) {
        throw 'Sentinel altered after first-run'
    }
    $buildDefault = Join-Path $rimeDir 'build\default.yaml'
    if (-not (Test-Path -LiteralPath $buildDefault -PathType Leaf) -or (Get-Item -LiteralPath $buildDefault).Length -le 0) {
        throw 'Compiled build\default.yaml missing after first-run'
    }
    $installedData = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME\x64\data'
    if (Test-Path -LiteralPath (Join-Path $installedData 'hagemi_pinyin_simp.schema.yaml') -PathType Leaf) {
        foreach ($rel in @(
            'build\weasel.yaml',
            'build\hagemi_pinyin_simp.schema.yaml',
            'build\hagemi_pinyin_simp.table.bin',
            'build\hagemi_pinyin_simp.prism.bin'
        )) {
            $p = Join-Path $rimeDir $rel
            if (-not (Test-Path -LiteralPath $p -PathType Leaf) -or (Get-Item -LiteralPath $p).Length -le 0) {
                throw "Compiled simplified artifact missing after first-run: $rel"
            }
        }
        $compiledWeasel = [IO.File]::ReadAllText((Join-Path $rimeDir 'build\weasel.yaml'), [Text.UTF8Encoding]::new($false))
        foreach ($tok in @('hagemi_fluent_light', 'hagemi_fluent_dark', 'horizontal: true', 'inline_preedit: true')) {
            if ($compiledWeasel -notmatch [regex]::Escape($tok)) {
                throw "Compiled build\weasel.yaml missing Fluent horizontal UI token: $tok"
            }
        }
        $compiledDefault = [IO.File]::ReadAllText((Join-Path $rimeDir 'build\default.yaml'), [Text.UTF8Encoding]::new($false))
        foreach ($tok in @('page_size: 9', 'bracketleft', 'bracketright')) {
            if ($compiledDefault -notmatch [regex]::Escape($tok)) {
                throw "Compiled build\default.yaml missing paging/page_size token: $tok"
            }
        }
        if (Test-Path -LiteralPath (Join-Path $installedData 'hagemi_modern_curated.dict.yaml') -PathType Leaf) {
            $packBin = Join-Path $rimeDir 'build\hagemi_modern_curated.table.bin'
            if (-not (Test-Path -LiteralPath $packBin -PathType Leaf) -or (Get-Item -LiteralPath $packBin).Length -le 0) {
                throw 'Compiled hagemi_modern_curated.table.bin missing after first-run'
            }
        }
        if (Test-Path -LiteralPath (Join-Path $installedData 'hagemi_english.dict.yaml') -PathType Leaf) {
            foreach ($rel in @('build\hagemi_english.table.bin', 'build\hagemi_english.prism.bin')) {
                $ep = Join-Path $rimeDir $rel
                if (-not (Test-Path -LiteralPath $ep -PathType Leaf) -or (Get-Item -LiteralPath $ep).Length -le 0) {
                    throw "Compiled English dictionary artifact missing after first-run: $rel"
                }
            }
            $compiledSchema = [IO.File]::ReadAllText((Join-Path $rimeDir 'build\hagemi_pinyin_simp.schema.yaml'), [Text.UTF8Encoding]::new($false))
            foreach ($tok in @('table_translator@english', 'hagemi_english', 'initial_quality: 0.5')) {
                if ($compiledSchema -notmatch [regex]::Escape($tok)) {
                    throw "Compiled hagemi_pinyin_simp.schema.yaml missing English translator token: $tok"
                }
            }
        }
        if (Test-Path -LiteralPath (Join-Path $rimeDir 'luna_pinyin.custom.yaml')) {
            throw 'Unexpected legacy luna_pinyin.custom.yaml seeded for simplified base'
        }
    }

    # 2. Verify --status reports registered + server_ready
    $statusJson = (Invoke-Launcher @('--status') 0).Trim() | ConvertFrom-Json
    if (-not $statusJson.ordinary_medium -or -not $statusJson.registered -or -not $statusJson.server_ready) {
        throw "Unexpected --status after first-run: $($statusJson | ConvertTo-Json -Compress)"
    }

    # 3. Idempotent retry while server is already running
    [void](Invoke-Launcher @('--first-run', '--quiet') 0)

    # 4. Live redeploy while server is running
    [void](Invoke-Launcher @('--deploy', '--quiet') 0)
    if ([IO.File]::ReadAllText($sentinel, [Text.UTF8Encoding]::new($false)) -cne $SentinelValue) {
        throw 'Sentinel altered after live deploy'
    }

    # 5. Graceful quit
    [void](Invoke-Launcher @('--quit', '--quiet') 0)
    exit 0
}

if ($Mode -eq 'verify-upgrade') {
    if (-not (Test-Path -LiteralPath $sentinel -PathType Leaf) -or
        [IO.File]::ReadAllText($sentinel, [Text.UTF8Encoding]::new($false)) -cne $SentinelValue) {
        throw 'User dictionary sentinel lost or altered after MSI upgrade'
    }
    [void](Invoke-Launcher @('--deploy', '--quiet') 0)
    $statusJson = (Invoke-Launcher @('--status') 0).Trim() | ConvertFrom-Json
    if (-not $statusJson.registered -or -not $statusJson.server_ready) {
        throw "Post-upgrade launcher status not ready: $($statusJson | ConvertTo-Json -Compress)"
    }
    [void](Invoke-Launcher @('--quit', '--quiet') 0)
    exit 0
}

if ($Mode -eq 'verify-sentinel') {
    if (-not (Test-Path -LiteralPath $sentinel -PathType Leaf) -or
        [IO.File]::ReadAllText($sentinel, [Text.UTF8Encoding]::new($false)) -cne $SentinelValue) {
        throw 'User dictionary sentinel lost or altered after MSI uninstall'
    }
    exit 0
}
