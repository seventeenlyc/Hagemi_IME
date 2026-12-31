# Hosted-only end-to-end Windows Installer (MSI) lifecycle verification:
#   1. Clean silent install (v0.1.0) -> flat layout, ARP, COM/TSF dual-view, shortcuts, Run key
#   2. Real standard-account user-session first-run, live deploy, quit, and userdb sentinel
#   3. Cross-version MajorUpgrade (v0.1.0 -> v0.1.1) while x64 TSF DLL is locked by SEC_IMAGE
#   4. Post-upgrade standard-account verify + sentinel preservation
#   5. Uninstall via ARP ProductCode while x64 TSF DLL is locked by SEC_IMAGE (no deadlock)
#   6. Simulated reboot cleanup -> clean reinstall -> clean zero-residue uninstall + sentinel intact
param(
    [Parameter(Mandatory = $true)][string]$MsiV1,
    [Parameter(Mandatory = $true)][string]$MsiV2,
    [Parameter(Mandatory = $true)][string]$LogDir,
    [Parameter(Mandatory = $true)][string]$ReportPath,
    [string]$Version1 = '0.1.0',
    [string]$Version2 = '0.1.1'
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
    $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME') {
    throw 'Hosted MSI lifecycle test may ONLY run on disposable GitHub-hosted Windows runners'
}
if (-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5) {
    throw 'Requires x64 Windows PowerShell 5.1'
}

Import-Module Microsoft.PowerShell.LocalAccounts -ErrorAction Stop
Add-Type -TypeDefinition (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'standard_account_launcher.cs') -Raw)

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
try {
    if (-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Hosted MSI lifecycle runner requires administrator privileges'
    }
    $ownerSid = $identity.User
} finally { $identity.Dispose() }

New-Item -ItemType Directory -Path $LogDir -Force | Out-Null
$programFiles = [Environment]::GetFolderPath('ProgramFiles')
$installRoot = Join-Path $programFiles 'HagemiIME'
$startMenuDir = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Hagemi IME'
$clsid = '{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
$profileGuid = '{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
$weaselClsid = '{A3F4CDED-B1E9-41EE-9CA6-7B4D0DE6CB0A}'
$languages = @('0x00000404', '0x00000804', '0x00000c04', '0x00001004', '0x00001404')
$ps51 = Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe'

if (Test-Path -LiteralPath $installRoot) {
    throw "Refusing to run: $installRoot already exists"
}

function Invoke-MsiExec([string[]]$Arguments, [string]$LogFile, [int[]]$AllowedExitCodes) {
    $msiexec = Join-Path ([Environment]::SystemDirectory) 'msiexec.exe'
    $allArgs = $Arguments + @('/qn', 'REBOOT=ReallySuppress', '/l*v', "`"$LogFile`"")
    $p = Start-Process -FilePath $msiexec -ArgumentList ($allArgs -join ' ') -PassThru -NoNewWindow
    try {
        [void]$p.Handle
        if (-not $p.WaitForExit(240000)) {
            $p.Kill()
            $p.WaitForExit()
            throw "msiexec timeout: $($allArgs -join ' ')"
        }
        $code = [int]$p.ExitCode
        if ($AllowedExitCodes -notcontains $code) {
            $tail = if (Test-Path -LiteralPath $LogFile) { (Get-Content -LiteralPath $LogFile -Tail 40) -join "`n" } else { '' }
            throw "msiexec failed with exit=$code (allowed=$($AllowedExitCodes -join ',')) for $($allArgs -join ' ')`n--- LOG TAIL ---`n$tail"
        }
        return $code
    } finally { $p.Dispose() }
}

function Get-HagemiArpEntries {
    $found = @()
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    try {
        $uninst = $base.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Uninstall')
        if ($null -ne $uninst) {
            try {
                foreach ($subName in $uninst.GetSubKeyNames()) {
                    $sub = $uninst.OpenSubKey($subName)
                    if ($null -ne $sub) {
                        try {
                            if ([string]$sub.GetValue('DisplayName') -ceq 'Hagemi IME') {
                                $found += [pscustomobject]@{
                                    ProductCode    = $subName
                                    DisplayName    = [string]$sub.GetValue('DisplayName')
                                    DisplayVersion = [string]$sub.GetValue('DisplayVersion')
                                    Publisher      = [string]$sub.GetValue('Publisher')
                                }
                            }
                        } finally { $sub.Dispose() }
                    }
                }
            } finally { $uninst.Dispose() }
        }
    } finally { $base.Dispose() }
    return @($found)
}

function Assert-UpstreamWeaselUntouched {
    foreach ($view in @([Microsoft.Win32.RegistryView]::Registry64, [Microsoft.Win32.RegistryView]::Registry32)) {
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, $view)
        try {
            foreach ($p in @("Software\Classes\CLSID\$weaselClsid", "Software\Microsoft\CTF\TIP\$weaselClsid")) {
                $sub = $key.OpenSubKey($p)
                if ($null -ne $sub) { $sub.Dispose(); throw "Unexpected upstream Weasel key created: $p" }
            }
        } finally { $key.Dispose() }
    }
}

function Assert-TsfRegistered {
    foreach ($view in @([Microsoft.Win32.RegistryView]::Registry64, [Microsoft.Win32.RegistryView]::Registry32)) {
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, $view)
        try {
            $dll = if ($view -eq [Microsoft.Win32.RegistryView]::Registry64) { 'x64\HagemiIMEx64.dll' } else { 'x86\HagemiIME.dll' }
            $expectedDll = Join-Path $installRoot $dll
            $inproc = $key.OpenSubKey("Software\Classes\CLSID\$clsid\InprocServer32")
            $lr = $key.OpenSubKey("Software\Microsoft\CTF\TIP\$clsid\LanguageProfile")
            try {
                if ($null -eq $inproc -or $null -eq $lr) { throw "Missing COM/TIP key in view $view" }
                if ([string]$inproc.GetValue('') -ine $expectedDll) {
                    throw "InprocServer32 mismatch in $view : got '$([string]$inproc.GetValue(''))', expected '$expectedDll'"
                }
                if ([string]$inproc.GetValue('ThreadingModel') -cne 'Apartment') {
                    throw "ThreadingModel mismatch in $view"
                }
                if (@(Compare-Object $languages @($lr.GetSubKeyNames()) -CaseSensitive).Count -ne 0) {
                    throw "TIP language list mismatch in $view"
                }
                foreach ($lang in $languages) {
                    $lk = $lr.OpenSubKey($lang)
                    try {
                        if ($null -eq $lk -or @(Compare-Object @($profileGuid) @($lk.GetSubKeyNames()) -CaseSensitive).Count -ne 0) {
                            throw "TIP profile GUID mismatch for $lang in $view"
                        }
                    } finally { if ($null -ne $lk) { $lk.Dispose() } }
                }
            } finally {
                if ($null -ne $inproc) { $inproc.Dispose() }
                if ($null -ne $lr) { $lr.Dispose() }
            }
        } finally { $key.Dispose() }
    }
    Assert-UpstreamWeaselUntouched
}

function Assert-TsfAbsent {
    foreach ($view in @([Microsoft.Win32.RegistryView]::Registry64, [Microsoft.Win32.RegistryView]::Registry32)) {
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, $view)
        try {
            foreach ($p in @("Software\Classes\CLSID\$clsid", "Software\Microsoft\CTF\TIP\$clsid")) {
                $sub = $key.OpenSubKey($p)
                if ($null -ne $sub) { $sub.Dispose(); throw "Residual product COM/TIP key in $view : $p" }
            }
        } finally { $key.Dispose() }
    }
    Assert-UpstreamWeaselUntouched
}

function Assert-NoLegacySlotResidue {
    foreach ($bad in @('active', 'parked', 'staged', '.incoming-copy', 'runtime-ready.v1', 'journal.v1', 'hagemi-install.lock')) {
        if (Test-Path -LiteralPath (Join-Path $installRoot $bad)) {
            throw "Unexpected legacy generation residue found: $bad"
        }
    }
}

function Get-RunAutoStartValue {
    $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    try {
        $run = $key.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Run')
        if ($null -eq $run) { return $null }
        try { return $run.GetValue('HagemiIME', $null) } finally { $run.Dispose() }
    } finally { $key.Dispose() }
}

function Get-PendingFileRenames {
    $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    try {
        $sm = $key.OpenSubKey('SYSTEM\CurrentControlSet\Control\Session Manager')
        if ($null -eq $sm) { return @() }
        try {
            $vals = $sm.GetValue('PendingFileRenameOperations', $null)
            if ($null -eq $vals) { return @() }
            return @($vals)
        } finally { $sm.Dispose() }
    } finally { $key.Dispose() }
}

# Prepare one disposable non-administrator Windows account for real user-session tests.
$nonce = [guid]::NewGuid().ToString('N')
$userName = 'hmsi' + $nonce.Substring(0, 10)
$sentinelVal = "HAGEMI-USERDB-SENTINEL-$nonce"
$workDir = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) ("HagemiMsiWork-$nonce")
$userObj = $null
$secPw = $null
$holderProc = $null
$holderStopFile = $null
$holderScriptPath = $null

function Start-ExternalLockHolder([string[]]$ImagePaths, [string[]]$DenyDeletePaths) {
    if ($null -ne $script:holderProc) { throw 'External lock holder already running' }
    $token = [guid]::NewGuid().ToString('N')
    $readyFile = Join-Path $LogDir "lock-ready-$token.txt"
    $stopFile = Join-Path $LogDir "lock-stop-$token.txt"
    $holderScript = Join-Path $LogDir "lock-holder-$token.ps1"
    $imgLiteral = ($ImagePaths | ForEach-Object { "'" + $_.Replace("'", "''") + "'" }) -join ','
    $denLiteral = ($DenyDeletePaths | ForEach-Object { "'" + $_.Replace("'", "''") + "'" }) -join ','
    $code = @"
Set-StrictMode -Version Latest
`$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class HagemiExternalLock {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security, uint creation, uint flags, IntPtr template);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  static extern SafeFileHandle CreateFileMappingW(SafeFileHandle file, IntPtr security, uint protection, uint high, uint low, string name);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern IntPtr MapViewOfFile(SafeFileHandle mapping, uint access, uint high, uint low, UIntPtr bytes);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool UnmapViewOfFile(IntPtr view);
  [StructLayout(LayoutKind.Sequential)]
  struct Mbi { public IntPtr BaseAddress, AllocationBase; public uint AllocationProtect; public UIntPtr RegionSize; public uint State, Protect, Type; }
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern UIntPtr VirtualQuery(IntPtr address, out Mbi info, UIntPtr size);
  public static IntPtr OpenImage(string path) {
    using (var f = CreateFileW(path, 0x80000000, 7, IntPtr.Zero, 3, 0x00200000, IntPtr.Zero)) {
      if (f.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
      using (var m = CreateFileMappingW(f, IntPtr.Zero, 0x01000002, 0, 0, null)) {
        if (m.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
        var v = MapViewOfFile(m, 4, 0, 0, UIntPtr.Zero);
        if (v == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());
        Mbi info;
        if (VirtualQuery(v, out info, new UIntPtr((uint)Marshal.SizeOf(typeof(Mbi)))) == UIntPtr.Zero ||
            info.Type != 0x01000000 || info.AllocationBase != v || Marshal.ReadInt16(v) != 0x5a4d) {
          UnmapViewOfFile(v);
          throw new InvalidOperationException("MEM_IMAGE view verification failed");
        }
        return v;
      }
    }
  }
  public static void CloseImage(IntPtr v) {
    if (v != IntPtr.Zero) UnmapViewOfFile(v);
  }
}
'@
`$views = New-Object System.Collections.Generic.List[IntPtr]
`$handles = New-Object System.Collections.Generic.List[IDisposable]
try {
  foreach (`$p in @($imgLiteral)) {
    if (`$p) { `$views.Add([HagemiExternalLock]::OpenImage(`$p)) }
  }
  foreach (`$p in @($denLiteral)) {
    if (`$p) { `$handles.Add([IO.File]::Open(`$p, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)) }
  }
  [IO.File]::WriteAllText('$($readyFile.Replace("'", "''"))', "READY", [Text.Encoding]::ASCII)
  while (-not (Test-Path -LiteralPath '$($stopFile.Replace("'", "''"))')) {
    Start-Sleep -Milliseconds 100
  }
} finally {
  foreach (`$h in `$handles) { try { `$h.Dispose() } catch {} }
  foreach (`$v in `$views) { try { [HagemiExternalLock]::CloseImage(`$v) } catch {} }
}
"@
    [IO.File]::WriteAllText($holderScript, $code, [Text.UTF8Encoding]::new($false))
    $script:holderStopFile = $stopFile
    $script:holderScriptPath = $holderScript
    $p = Start-Process -FilePath $ps51 -ArgumentList "-NoLogo -NoProfile -NonInteractive -File `"$holderScript`"" -PassThru -WindowStyle Hidden
    [void]$p.Handle
    $script:holderProc = $p
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($p.HasExited) { throw "External lock holder exited prematurely with code $($p.ExitCode)" }
        if (Test-Path -LiteralPath $readyFile) { return }
        Start-Sleep -Milliseconds 100
    }
    throw 'Timed out waiting for external lock holder readiness'
}

function Assert-ExternalHolderStillAlive([string]$Context) {
    if ($null -eq $script:holderProc -or $script:holderProc.HasExited) {
        throw "External host process holding TSF DLL was unexpectedly terminated during $Context"
    }
}

function Release-ExternalLocks {
    if ($null -ne $script:holderStopFile) {
        try { [IO.File]::WriteAllText($script:holderStopFile, 'STOP', [Text.Encoding]::ASCII) } catch {}
    }
    if ($null -ne $script:holderProc) {
        try {
            if (-not $script:holderProc.WaitForExit(15000)) {
                $script:holderProc.Kill()
                $script:holderProc.WaitForExit()
            }
        } finally {
            $script:holderProc.Dispose()
            $script:holderProc = $null
        }
    }
    $script:holderStopFile = $null
}

try {
    $secPw = ConvertTo-SecureString ('aZ9!' + [guid]::NewGuid().ToString('N')) -AsPlainText -Force
    $userObj = New-LocalUser -Name $userName -Password $secPw -AccountNeverExpires -PasswordNeverExpires -UserMayNotChangePassword
    $userSid = $userObj.SID
    $usersGroupSid = [Security.Principal.SecurityIdentifier]::new('S-1-5-32-545')
    if (-not @(Get-LocalGroupMember -SID $usersGroupSid | Where-Object { $_.SID.Value -ceq $userSid.Value }).Count) {
        Add-LocalGroupMember -SID $usersGroupSid -Member $userObj
    }

    New-Item -ItemType Directory -Path $workDir | Out-Null
    $acl = New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true, $false)
    $acl.SetOwner($ownerSid)
    $inherit = [Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
    $prop = [Security.AccessControl.PropagationFlags]::None
    $allow = [Security.AccessControl.AccessControlType]::Allow
    foreach ($p in @($ownerSid, [Security.Principal.SecurityIdentifier]::new('S-1-5-18'))) {
        $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($p, [Security.AccessControl.FileSystemRights]::FullControl, $inherit, $prop, $allow))
    }
    $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($userSid, [Security.AccessControl.FileSystemRights]::ReadAndExecute, $inherit, $prop, $allow))
    Set-Acl -LiteralPath $workDir -AclObject $acl
    $childScript = Join-Path $workDir 'test_msi_hosted_child.ps1'
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'test_msi_hosted_child.ps1') -Destination $childScript

    function Run-StandardChild([string]$Mode) {
        $argsLine = "`"$ps51`" -NoLogo -NoProfile -NonInteractive -File `"$childScript`" -Mode $Mode -SentinelValue `"$sentinelVal`""
        $rc = [HagemiStandardLaunch]::RunContained($userName, $env:COMPUTERNAME, $secPw, $ps51, $argsLine, $workDir, $userSid.Value)
        if (-not [HagemiStandardLaunch]::ChildStopped) { throw "Standard child descendants not stopped for $Mode" }
        if ($rc -ne 0) { throw "Standard child scenario '$Mode' failed with exit=$rc" }
    }

    Assert-TsfAbsent

    # === SCENE 1: Fresh install v1 ===
    Write-Host "=== Scene 1: Fresh silent MSI install v$Version1 ==="
    $rcInstallV1 = Invoke-MsiExec @('/i', "`"$MsiV1`"") (Join-Path $LogDir '01-install-v1.log') @(0)
    Assert-NoLegacySlotResidue
    Assert-TsfRegistered
    $arpV1 = @(Get-HagemiArpEntries)
    if ($arpV1.Count -ne 1 -or $arpV1[0].DisplayVersion -cne $Version1) {
        throw "Unexpected ARP after v$Version1 install: $($arpV1 | ConvertTo-Json -Compress)"
    }
    $productCodeV1 = $arpV1[0].ProductCode
    $manifestV1 = Get-Content -LiteralPath (Join-Path $installRoot 'payload-manifest.json') -Raw | ConvertFrom-Json
    if ($manifestV1.version -cne $Version1) { throw "payload-manifest version mismatch after v$Version1" }
    $runVal = Get-RunAutoStartValue
    if (-not $runVal -or $runVal -notlike '*HagemiIME-Launcher.exe*') { throw "Missing Run autostart value: $runVal" }
    $shortcuts = @(Get-ChildItem -LiteralPath $startMenuDir -Filter '*.lnk' -Force)
    if ($shortcuts.Count -ne 3) { throw "Expected 3 Start Menu shortcuts, found $($shortcuts.Count)" }
    Write-Host "Scene 1 PASS: ProductCode=$productCodeV1, ARP=$Version1, dual-view COM/TIP + 3 shortcuts + Run autostart"

    # === SCENE 2: Standard non-admin user first-run, live deploy, quit, sentinel ===
    Write-Host '=== Scene 2: Real standard-account first-run + user dictionary sentinel ==='
    Run-StandardChild 'first-run'
    Write-Host 'Scene 2 PASS: standard user first-run, idempotent retry, live deploy, quit, sentinel intact'

    # === SCENE 3: MajorUpgrade v1 -> v2 while external process holds dual-arch SEC_IMAGE locks ===
    Write-Host "=== Scene 3: MajorUpgrade v$Version1 -> v$Version2 under external dual-arch SEC_IMAGE lock ==="
    $x64Dll = Join-Path $installRoot 'x64\HagemiIMEx64.dll'
    $x86Dll = Join-Path $installRoot 'x86\HagemiIME.dll'
    Start-ExternalLockHolder -ImagePaths @($x64Dll, $x86Dll) -DenyDeletePaths @()
    $rcUpgradeLocked = Invoke-MsiExec @('/i', "`"$MsiV2`"") (Join-Path $LogDir '02-upgrade-locked.log') @(0, 3010)
    Assert-ExternalHolderStillAlive 'Scene 3 locked MajorUpgrade'
    $pendingAfterUpgrade = @(Get-PendingFileRenames | Where-Object { $_ -like '*HagemiIME*' -or $_ -like '*Config.Msi*' })
    Release-ExternalLocks

    Assert-NoLegacySlotResidue
    Assert-TsfRegistered
    $arpV2 = @(Get-HagemiArpEntries)
    if ($arpV2.Count -ne 1 -or $arpV2[0].DisplayVersion -cne $Version2) {
        throw "Unexpected ARP after MajorUpgrade: $($arpV2 | ConvertTo-Json -Compress)"
    }
    $productCodeV2 = $arpV2[0].ProductCode
    if ($productCodeV2 -ceq $productCodeV1) { throw 'Expected new ProductCode after MajorUpgrade' }
    $manifestV2 = Get-Content -LiteralPath (Join-Path $installRoot 'payload-manifest.json') -Raw | ConvertFrom-Json
    if ($manifestV2.version -cne $Version2) { throw 'payload-manifest version mismatch after MajorUpgrade' }
    Write-Host "Scene 3 PASS: locked MajorUpgrade exit=$rcUpgradeLocked, external host untouched, ProductCode=$productCodeV2, ARP=$Version2, pending_entries=$($pendingAfterUpgrade.Count)"

    # === SCENE 4: Post-upgrade standard-account verify + sentinel ===
    Write-Host '=== Scene 4: Post-upgrade standard user deploy & sentinel verification ==='
    Run-StandardChild 'verify-upgrade'
    Write-Host 'Scene 4 PASS: upgraded runtime healthy and user dictionary sentinel intact'

    # === SCENE 5: Uninstall via ARP ProductCode while external process holds dual-arch SEC_IMAGE + deny-delete locks ===
    Write-Host '=== Scene 5: ARP ProductCode uninstall under external dual-arch SEC_IMAGE + deny-delete locks ==='
    Start-ExternalLockHolder -ImagePaths @($x64Dll, $x86Dll) -DenyDeletePaths @((Join-Path $installRoot 'x64\rime.dll'))
    $rcUninstallLocked = Invoke-MsiExec @('/x', $productCodeV2) (Join-Path $LogDir '03-uninstall-locked.log') @(0, 3010)
    Assert-ExternalHolderStillAlive 'Scene 5 locked ARP uninstall'
    $pendingAfterUninstall = @(Get-PendingFileRenames | Where-Object { $_ -like '*HagemiIME*' -or $_ -like '*Config.Msi*' })

    Assert-TsfAbsent
    Assert-NoLegacySlotResidue
    if (@(Get-HagemiArpEntries).Count -ne 0) { throw 'ARP entry still present after locked uninstall' }
    if ($null -ne (Get-RunAutoStartValue)) { throw 'Run autostart key still present after locked uninstall' }
    if (Test-Path -LiteralPath $startMenuDir) { throw 'Start Menu folder still present after locked uninstall' }
    if ($rcUninstallLocked -eq 3010 -and $pendingAfterUninstall.Count -eq 0) {
        throw 'Expected PendingFileRenameOperations entry when locked uninstall returned 3010'
    }
    Run-StandardChild 'verify-sentinel'
    Write-Host "Scene 5 PASS: locked ARP uninstall exit=$rcUninstallLocked, external host untouched, COM/TSF/ARP/Run/StartMenu cleared immediately, zero parked deadlock, sentinel intact, pending_entries=$($pendingAfterUninstall.Count)"

    # === SCENE 6: Reinstall WHILE external locks are still held (no reboot yet!) -> release locks -> clean zero-residue uninstall ===
    Write-Host '=== Scene 6: Reinstall while external locks are STILL held (no-reboot recovery) + clean uninstall ==='
    $rcReinstallWhileLocked = Invoke-MsiExec @('/i', "`"$MsiV2`"") (Join-Path $LogDir '04-reinstall-while-locked.log') @(0, 3010)
    Assert-ExternalHolderStillAlive 'Scene 6 no-reboot locked reinstall'
    Release-ExternalLocks

    Assert-NoLegacySlotResidue
    Assert-TsfRegistered
    $arpRe = @(Get-HagemiArpEntries)
    if ($arpRe.Count -ne 1 -or $arpRe[0].ProductCode -cne $productCodeV2) {
        throw 'Reinstall ARP mismatch after locked recovery'
    }
    $rcUninstallClean = Invoke-MsiExec @('/x', $productCodeV2) (Join-Path $LogDir '05-uninstall-clean.log') @(0)
    Assert-TsfAbsent
    if (@(Get-HagemiArpEntries).Count -ne 0) { throw 'ARP entry remained after clean uninstall' }
    if (Test-Path -LiteralPath $installRoot) { throw "Install directory remained after clean unlocked uninstall: $installRoot" }
    Run-StandardChild 'verify-sentinel'
    Write-Host "Scene 6 PASS: no-reboot locked reinstall exit=$rcReinstallWhileLocked + clean zero-residue uninstall exit=$rcUninstallClean + user dictionary sentinel intact"

    $report = [ordered]@{
        scope                             = 'hosted_windows_msi_full_lifecycle'
        review_commit                     = $env:GITHUB_SHA
        install_root                      = $installRoot
        v1_product_code                   = $productCodeV1
        v2_product_code                   = $productCodeV2
        scene1_fresh_install_exit         = $rcInstallV1
        scene2_standard_first_run_pass    = $true
        scene3_locked_major_upgrade_exit  = $rcUpgradeLocked
        scene3_pending_rename_count       = $pendingAfterUpgrade.Count
        scene4_post_upgrade_runtime_pass  = $true
        scene5_locked_arp_uninstall_exit  = $rcUninstallLocked
        scene5_pending_rename_count       = $pendingAfterUninstall.Count
        scene6_locked_reinstall_exit      = $rcReinstallWhileLocked
        scene6_clean_uninstall_exit       = $rcUninstallClean
        user_dictionary_sentinel_intact   = $true
        external_host_never_killed        = $true
        upstream_weasel_untouched         = $true
        zero_legacy_active_or_parked_slot = $true
        production_release_ready          = $false
        public_release_allowed            = $false
    }
    [IO.File]::WriteAllText($ReportPath, ($report | ConvertTo-Json -Depth 4) + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
    Write-Host "ALL 6 HOSTED MSI LIFECYCLE SCENES PASS -> $ReportPath"
} finally {
    try { Release-ExternalLocks } catch {}
    if ($null -ne $secPw) { $secPw.Dispose() }
    if ($null -ne $userObj) {
        try {
            $sidStr = $userObj.SID.Value
            for ($i = 0; $i -lt 30; $i++) {
                $profiles = @(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$sidStr'")
                if (-not @($profiles | Where-Object { $_.Loaded }).Count) { break }
                Start-Sleep -Milliseconds 500
            }
            foreach ($prof in @(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$sidStr'")) {
                if ($prof.SID -ceq $sidStr -and -not $prof.Special -and -not $prof.Loaded) {
                    Remove-CimInstance -InputObject $prof
                }
            }
        } catch {}
        try { Remove-LocalUser -SID $userObj.SID } catch {}
    }
    if (Test-Path -LiteralPath $workDir) {
        try { Remove-Item -LiteralPath $workDir -Recurse -Force } catch {}
    }
}
