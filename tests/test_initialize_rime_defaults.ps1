<#
.SYNOPSIS
  Standalone automated tests for scripts/initialize_rime_defaults.ps1.

.DESCRIPTION
  Runs purely inside synthetic temporary directories. Never touches %APPDATA%\Rime,
  %APPDATA%\HagemiIME\Rime, build/, Program Files, or registry.

.COMPATIBILITY
  Windows PowerShell 5.1 and PowerShell 7+.
#>
[CmdletBinding()]
param()

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent $scriptDir
$sut = Join-Path $repoRoot 'scripts\initialize_rime_defaults.ps1'
if (-not (Test-Path -LiteralPath $sut -PathType Leaf)) {
    throw "Script under test not found: $sut"
}

$expectedDefault = "patch:`n  ascii_composer/switch_key/Shift_L: commit_code`n  ascii_composer/switch_key/Shift_R: commit_code`n"
$expectedLuna = "patch:`n  switches/@2/reset: 1`n"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

$passed = 0
$failed = 0
$skipped = 0

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw "ASSERTION FAILED: $Message"
    }
}

function Assert-NoUtf8Bom {
    param([byte[]]$Bytes, [string]$Label)
    if ($Bytes.Length -ge 3) {
        $hasBom = ($Bytes[0] -eq 0xEF -and $Bytes[1] -eq 0xBB -and $Bytes[2] -eq 0xBF)
        Assert-True (-not $hasBom) "$Label must not contain UTF-8 BOM (EF BB BF)."
    }
}

function Invoke-Sut {
    param([string]$RootArg)
    $psExe = (Get-Process -Id $PID).Path
    $argsList = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $sut, '-UserDataRoot', $RootArg)
    $saved = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        $output = & $psExe @argsList 2>&1
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $saved }
    return [pscustomobject]@{
        ExitCode = $code
        Output   = ($output | Out-String).Trim()
    }
}

function Run-Test {
    param([string]$Name, [scriptblock]$Body)
    try {
        & $Body
        Write-Host "[PASS] $Name"
        $script:passed++
    }
    catch {
        if ($_.Exception.Message -like 'SKIP:*') {
            Write-Host "[SKIP] $Name - $($_.Exception.Message.Substring(5).Trim())"
            $script:skipped++
        }
        else {
            Write-Host "[FAIL] $Name - $($_.Exception.Message)"
            $script:failed++
        }
    }
}

$workBase = Join-Path ([System.IO.Path]::GetTempPath()) ('hagemi_064_test_' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $workBase | Out-Null

try {
    Run-Test '1_fresh_dir_creates_exact_no_bom_files' {
        $d = Join-Path $workBase 'case_fresh'
        New-Item -ItemType Directory -Path $d | Out-Null
        $res = Invoke-Sut -RootArg $d
        Assert-True ($res.ExitCode -eq 0) "Expected exit 0, got $($res.ExitCode): $($res.Output)"

        $f1 = Join-Path $d 'default.custom.yaml'
        $f2 = Join-Path $d 'luna_pinyin.custom.yaml'
        Assert-True (Test-Path -LiteralPath $f1 -PathType Leaf) 'default.custom.yaml missing'
        Assert-True (Test-Path -LiteralPath $f2 -PathType Leaf) 'luna_pinyin.custom.yaml missing'

        $b1 = [System.IO.File]::ReadAllBytes($f1)
        $b2 = [System.IO.File]::ReadAllBytes($f2)
        Assert-NoUtf8Bom -Bytes $b1 -Label 'default.custom.yaml'
        Assert-NoUtf8Bom -Bytes $b2 -Label 'luna_pinyin.custom.yaml'
        Assert-True ($utf8NoBom.GetString($b1) -ceq $expectedDefault) 'default.custom.yaml content mismatch'
        Assert-True ($utf8NoBom.GetString($b2) -ceq $expectedLuna) 'luna_pinyin.custom.yaml content mismatch'
    }

    Run-Test '2_existing_empty_files_are_preserved' {
        $d = Join-Path $workBase 'case_zero'
        New-Item -ItemType Directory -Path $d | Out-Null
        $f1 = Join-Path $d 'default.custom.yaml'
        $f2 = Join-Path $d 'luna_pinyin.custom.yaml'
        [System.IO.File]::WriteAllBytes($f1, [byte[]]@())
        [System.IO.File]::WriteAllBytes($f2, [byte[]]@())

        $res = Invoke-Sut -RootArg $d
        Assert-True ($res.ExitCode -eq 0) "Expected exit 0, got $($res.ExitCode): $($res.Output)"
        $b1 = [System.IO.File]::ReadAllBytes($f1)
        $b2 = [System.IO.File]::ReadAllBytes($f2)
        Assert-True ($b1.Length -eq 0 -and $b2.Length -eq 0) 'Existing empty user files must stay empty'
        $json=$res.Output | ConvertFrom-Json
        Assert-True (@($json.files | Where-Object action -eq 'preserved_empty').Count -eq 2) 'Expected preserved_empty results'
    }

    Run-Test '3_idempotent_second_run_keeps_bytes_and_mtime' {
        $d = Join-Path $workBase 'case_idempotent'
        New-Item -ItemType Directory -Path $d | Out-Null
        $r1 = Invoke-Sut -RootArg $d
        Assert-True ($r1.ExitCode -eq 0) "First run failed: $($r1.Output)"

        $f1 = Join-Path $d 'default.custom.yaml'
        $mtime1 = (Get-Item -LiteralPath $f1).LastWriteTimeUtc
        Start-Sleep -Milliseconds 150

        $r2 = Invoke-Sut -RootArg $d
        Assert-True ($r2.ExitCode -eq 0) "Second run failed: $($r2.Output)"
        $mtime2 = (Get-Item -LiteralPath $f1).LastWriteTimeUtc
        Assert-True ($mtime1 -eq $mtime2) 'Second run must not rewrite existing non-empty file'
    }

    Run-Test '4_existing_non_empty_user_config_preserved' {
        $d = Join-Path $workBase 'case_preserve'
        New-Item -ItemType Directory -Path $d | Out-Null
        $custom1 = "patch:`n  menu/page_size: 9`n"
        $custom2 = "patch:`n  switches/@2/reset: 0`n"
        $f1 = Join-Path $d 'default.custom.yaml'
        $f2 = Join-Path $d 'luna_pinyin.custom.yaml'
        [System.IO.File]::WriteAllBytes($f1, $utf8NoBom.GetBytes($custom1))
        [System.IO.File]::WriteAllBytes($f2, $utf8NoBom.GetBytes($custom2))

        $res = Invoke-Sut -RootArg $d
        Assert-True ($res.ExitCode -eq 0) "Expected exit 0: $($res.Output)"
        Assert-True ($utf8NoBom.GetString([System.IO.File]::ReadAllBytes($f1)) -ceq $custom1) 'custom default.custom.yaml overwritten'
        Assert-True ($utf8NoBom.GetString([System.IO.File]::ReadAllBytes($f2)) -ceq $custom2) 'custom luna_pinyin.custom.yaml overwritten'
    }

    Run-Test '5_invalid_and_missing_paths_fail_closed' {
        $nonExistent = Join-Path $workBase 'does_not_exist_xyz'
        foreach ($bad in @('', '   ', 'relative/path', 'C:relative', '\relative', ($workBase+'\.'), ($workBase+':stream'), $nonExistent, (Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'Rime'))) {
            $res = Invoke-Sut -RootArg $bad
            Assert-True ($res.ExitCode -ne 0) "Expected non-zero exit for invalid root '$bad'"
        }
        Assert-True (-not (Test-Path -LiteralPath $nonExistent)) 'Failed run must not create missing root'
    }

    Run-Test '6_reparse_point_rejected' {
        $targetDir = Join-Path $workBase 'real_target'
        $linkDir = Join-Path $workBase 'junction_link'
        New-Item -ItemType Directory -Path $targetDir | Out-Null

        $linkCreated = $false
        try {
            New-Item -ItemType Junction -Path $linkDir -Target $targetDir -ErrorAction Stop | Out-Null
            $linkCreated = $true
        }
        catch {
            throw "Runner environment must exercise Junction rejection ($($_.Exception.Message))"
        }

        if ($linkCreated) {
            $res = Invoke-Sut -RootArg $linkDir
            Assert-True ($res.ExitCode -ne 0) "Expected non-zero exit for reparse point root"
            Assert-True (-not (Test-Path -LiteralPath (Join-Path $targetDir 'default.custom.yaml'))) 'Must not write through reparse point'
        }
    }

    Run-Test '7_readonly_zero_byte_preserved_without_temp_leak' {
        $d = Join-Path $workBase 'case_readonly'
        New-Item -ItemType Directory -Path $d | Out-Null
        $f1 = Join-Path $d 'default.custom.yaml'
        [System.IO.File]::WriteAllBytes($f1, [byte[]]@())
        $item = Get-Item -LiteralPath $f1
        $item.Attributes = $item.Attributes -bor [System.IO.FileAttributes]::ReadOnly

        $res = Invoke-Sut -RootArg $d
        Assert-True ($res.ExitCode -eq 0) 'Read-only empty file should be preserved'
        Assert-True ((Get-Item -LiteralPath $f1).Length -eq 0) 'Read-only empty file changed'
        $tmps = @(Get-ChildItem -LiteralPath $d -Filter '*.tmp' -Force)
        Assert-True ($tmps.Count -eq 0) 'No temporary files should remain after failure'
        # Restore attribute for cleanup
        $item.Attributes = $item.Attributes -band (-bnot [System.IO.FileAttributes]::ReadOnly)
    }

    Run-Test '8_concurrent_initializers_never_replace' {
        $d=Join-Path $workBase 'case_concurrent'
        New-Item -ItemType Directory -Path $d | Out-Null
        $file=Join-Path $d 'default.custom.yaml'
        [IO.File]::WriteAllText($file,'user-owned',$utf8NoBom)
        $before=(Get-Item -LiteralPath $file).LastWriteTimeUtc
        $exe=(Get-Process -Id $PID).Path
        $jobs=@()
        try {
            foreach($i in 1..2){
                $jobs+=Start-Job -ArgumentList $exe,$sut,$d -ScriptBlock {
                    param($p,$s,$r)
                    & $p -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $s -UserDataRoot $r
                    if($LASTEXITCODE -ne 0){throw "child exit $LASTEXITCODE"}
                }
            }
            foreach($job in $jobs){
                $finished=Wait-Job $job -Timeout 75
                Assert-True ($null -ne $finished -and $job.State -eq 'Completed') 'Concurrent initializer did not complete'
                $out=Receive-Job $job | Out-String
                $parsed=$out.Trim() | ConvertFrom-Json
                Assert-True ($parsed.status -eq 'ok') 'Concurrent result not ok'
            }
        } finally {
            foreach($job in $jobs){if($job.State -eq 'Running'){Stop-Job $job};Remove-Job $job -Force}
        }
        Assert-True ([IO.File]::ReadAllText($file) -ceq 'user-owned') 'User config changed'
        Assert-True ((Get-Item -LiteralPath $file).LastWriteTimeUtc -eq $before) 'User mtime changed'
        Assert-True ([IO.File]::ReadAllText((Join-Path $d 'luna_pinyin.custom.yaml')) -ceq $expectedLuna) 'New config incomplete'
        Assert-True (@(Get-ChildItem -LiteralPath $d -Filter '*.tmp' -Force).Count -eq 0) 'Temp file leaked'
    }
    Run-Test '9_target_junction_or_directory_rejected' {
        $d=Join-Path $workBase 'case_target_dir'
        New-Item -ItemType Directory -Path $d | Out-Null
        New-Item -ItemType Directory -Path (Join-Path $d 'default.custom.yaml') | Out-Null
        $res=Invoke-Sut $d
        Assert-True ($res.ExitCode -ne 0) 'Directory target accepted'
        Assert-True (-not (Test-Path -LiteralPath (Join-Path $d 'luna_pinyin.custom.yaml'))) 'Unexpected later write'
    }

    Run-Test '10_partial_failure_retry_preserves_first_file' {
        $d=Join-Path $workBase 'case_partial'
        New-Item -ItemType Directory -Path $d | Out-Null
        $blocked=Join-Path $d 'luna_pinyin.custom.yaml'
        New-Item -ItemType Directory -Path $blocked | Out-Null
        $first=Join-Path $d 'default.custom.yaml'
        $failure=Invoke-Sut $d
        Assert-True ($failure.ExitCode -ne 0) 'Expected failure on directory target'
        Assert-True ([IO.File]::ReadAllText($first) -ceq $expectedDefault) 'First successful seed absent'
        $mtime=(Get-Item -LiteralPath $first).LastWriteTimeUtc
        [IO.Directory]::Delete($blocked)
        $retry=Invoke-Sut $d
        Assert-True ($retry.ExitCode -eq 0) 'Retry failed'
        Assert-True ((Get-Item -LiteralPath $first).LastWriteTimeUtc -eq $mtime) 'Retry replaced first file'
        Assert-True ([IO.File]::ReadAllText($blocked) -ceq $expectedLuna) 'Retry did not seed second file'
        Assert-True (@(Get-ChildItem -LiteralPath $d -Filter '*.tmp' -Force).Count -eq 0) 'Temporary file leaked'
    }
}
finally {
    # Explicitly remove only the owned junction without traversing it.
    $ownedLink=Join-Path $workBase 'junction_link'
    if(Test-Path -LiteralPath $ownedLink){[IO.Directory]::Delete($ownedLink)}
    if(Test-Path -LiteralPath $workBase){
        $root=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')+'\hagemi_064_test_'
        if(-not ([IO.Path]::GetFullPath($workBase)).StartsWith($root,[StringComparison]::OrdinalIgnoreCase)){throw 'Cleanup scope mismatch'}
        Remove-Item -LiteralPath $workBase -Recurse -Force
    }
}

Write-Host "SUMMARY: passed=$passed failed=$failed skipped=$skipped"
if ($failed -gt 0 -or $skipped -gt 0 -or $passed -ne 10) {
    exit 1
}
exit 0
