# Test-only worker: invoked exclusively by the isolated runner's temporary standard-account process.
param([Parameter(Mandatory=$true)][string]$ExpectedSid,
      [Parameter(Mandatory=$true)][string]$Nonce)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if ($ExpectedSid -notmatch '^S-1-5-21-(\d+-){3}\d+$' -or $Nonce -notmatch '^[0-9a-f]{32}$') {
    throw 'Fixture identity arguments invalid'
}
$expectedRoot=Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) ('HagemiTipStandard-'+$Nonce)
if (-not [string]::Equals($PSScriptRoot,$expectedRoot,[StringComparison]::OrdinalIgnoreCase)) { throw 'Wrong fixture root' }
if ((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'fixture.sid') -Raw).Trim() -cne $ExpectedSid) {throw 'Fixture SID mismatch'}
if (-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5) {throw 'x64 PS5.1 required'}
$log=Join-Path $PSScriptRoot 'output/evidence.txt'
Start-Transcript -LiteralPath $log -Force | Out-Null
try {
    $id=[Security.Principal.WindowsIdentity]::GetCurrent()
    try {
        if($id.User.Value -cne $ExpectedSid -or $id.Name -notmatch '\\hmg[0-9a-f]{12}$'){throw 'Not the generated standard fixture account'}
        if(@($id.Groups | Where-Object {$_.Value -ceq 'S-1-5-32-544'}).Count -ne 0 -or
          ([Security.Principal.WindowsPrincipal]::new($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){
            throw 'Administrator token refused'
        }
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.ComponentModel;
public static class HagemiMediumToken {
 [DllImport("advapi32.dll",SetLastError=true)] static extern bool GetTokenInformation(IntPtr token,int kind,IntPtr value,int size,out int needed);
 public static string Integrity(IntPtr token) {
   int n; GetTokenInformation(token,25,IntPtr.Zero,0,out n);
   if(n<=IntPtr.Size)throw new Win32Exception(Marshal.GetLastWin32Error());
   IntPtr p=Marshal.AllocHGlobal(n);
   try {
     if(!GetTokenInformation(token,25,p,n,out n))throw new Win32Exception(Marshal.GetLastWin32Error());
     return new SecurityIdentifier(Marshal.ReadIntPtr(p)).Value;
   } finally {Marshal.FreeHGlobal(p);}
 }
}
'@
        if([HagemiMediumToken]::Integrity($id.Token) -cne 'S-1-16-8192'){throw 'Expected exact Medium integrity token'}
        if(-not (Test-Path -LiteralPath ('Registry::HKEY_USERS\'+$ExpectedSid))){throw 'Fixture user registry hive not loaded'}
        $profile=[Environment]::GetFolderPath('UserProfile')
        $profileKey='Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion\ProfileList\'+$ExpectedSid
        $recorded=(Get-ItemProperty -LiteralPath $profileKey -Name ProfileImagePath).ProfileImagePath
        $recorded=[Environment]::ExpandEnvironmentVariables([string]$recorded)
        if([string]::IsNullOrEmpty($profile) -or [string]::IsNullOrEmpty($recorded) -or
           -not (Test-Path -LiteralPath $profile -PathType Container) -or
           -not [string]::Equals([IO.Path]::GetFullPath($profile),[IO.Path]::GetFullPath($recorded),[StringComparison]::OrdinalIgnoreCase) -or
           ([IO.Path]::GetFileName($profile) -notmatch '^hmg[0-9a-f]{12}(\.[A-Za-z0-9_-]+)?$')){
            throw 'Fixture profile does not match the exact generated SID'
        }
        Write-Host "Standard account SID verified; no administrator group, Medium IL, loaded profile; session=$([Diagnostics.Process]::GetCurrentProcess().SessionId) PASS"
    } finally {$id.Dispose()}
    Import-Module International -ErrorAction Stop
    . (Join-Path $PSScriptRoot 'ensure_user_tip.ps1')
    . (Join-Path $PSScriptRoot 'user_tip_standard_fixture.ps1')
    . (Join-Path $PSScriptRoot 'enable_user_tip_targeted.ps1')
    . (Join-Path $PSScriptRoot 'user_tip_targeted_windows.ps1')
    Initialize-HagemiTargetedTipApi

    if (-not [string]::Equals((Get-HagemiProductTip),$fixedTip,[StringComparison]::Ordinal)){throw 'Product identity mismatch'}
    Assert-RegisteredProduct Registry64 (Join-Path $PSScriptRoot 'payload/weaselx64.dll')
    Assert-RegisteredProduct Registry32 (Join-Path $PSScriptRoot 'payload/weasel.dll')
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.ComponentModel;
namespace HagemiTipFixture {
 public static class InputApi {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
  static extern IntPtr LoadLibraryExW(string file, IntPtr reserved, uint flags);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, ExactSpelling=true, SetLastError=true)]
  static extern IntPtr GetProcAddress(IntPtr module, string name);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool FreeLibrary(IntPtr module);
  [UnmanagedFunctionPointer(CallingConvention.Winapi, CharSet=CharSet.Unicode)]
  [return: MarshalAs(UnmanagedType.Bool)]
  delegate bool Install(string profile,uint flags);
  public static int NativeCalls {get;private set;}
  public static bool Change(string tip, uint flags) {
   if(!String.Equals(tip,"0x0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}",StringComparison.Ordinal) ||
      (flags!=0 && flags!=0x80)) throw new ArgumentException("Unapproved fixture identity or flags.");
   // Microsoft Learn specifies BOOL return; restrict loader search to System32.
   IntPtr module=LoadLibraryExW("input.dll",IntPtr.Zero,0x00000800);
   if(module==IntPtr.Zero)throw new Win32Exception(Marshal.GetLastWin32Error());
   try {
    IntPtr fn=GetProcAddress(module,"InstallLayoutOrTip");
    if(fn==IntPtr.Zero)throw new Win32Exception(Marshal.GetLastWin32Error());
    NativeCalls++;
    return ((Install)Marshal.GetDelegateForFunctionPointer(fn,typeof(Install)))(tip,flags);
   } finally {FreeLibrary(module);}
  }
 }
}
'@


    # Read only fixed product keys in the disposable standard-user profile.
    function Read-ProductTipNode([Microsoft.Win32.RegistryKey]$key,[string]$relative,[int]$depth,[System.Collections.Generic.List[object]]$rows) {
        if($depth -gt 8 -or $rows.Count -ge 128){throw 'Product TIP evidence bounds exceeded'}
        $names=@($key.GetValueNames() | Sort-Object)
        $children=@($key.GetSubKeyNames() | Sort-Object)
        if($names.Count -gt 32 -or $children.Count -gt 32){throw 'Product TIP node too large'}
        $values=@(foreach($name in $names){
            if($name.Length -gt 128 -or $name -notmatch '^[A-Za-z0-9_. (){}-]*$'){throw 'Unexpected product value name'}
            $kind=$key.GetValueKind($name)
            $data=$null
            # Only DWORD data; no arbitrary strings or paths.
            if($kind -eq [Microsoft.Win32.RegistryValueKind]::DWord){
                $data=[int]$key.GetValue($name,$null,[Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            }
            [pscustomobject][ordered]@{Name=$name;Kind=[string]$kind;DWord=$data}
        })
        $rows.Add([pscustomobject][ordered]@{Path=$relative;Values=$values})
        foreach($part in $children){
            if($part.Length -gt 128 -or $part -notmatch '^[A-Za-z0-9_. (){}-]+$'){throw 'Unexpected product subkey name'}
            $next=$key.OpenSubKey($part,$false)
            if($null -eq $next){throw 'Product subkey changed during read'}
            try{Read-ProductTipNode $next ($relative+'\'+$part) ($depth+1) $rows}
            finally{$next.Dispose()}
        }
    }
    function Get-CurrentProductTipEvidence([string]$stage) {
        $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
        $snapshot=@(foreach($viewName in @('Registry64','Registry32')){
            $view=[Microsoft.Win32.RegistryView]$viewName
            $user=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser,$view)
            try{
                $com=$user.OpenSubKey("Software\Classes\CLSID\$clsid",$false)
                if($null -ne $com){$com.Dispose();throw "Current-user product COM shadow found in $viewName"}
                $tip=$user.OpenSubKey("Software\Microsoft\CTF\TIP\$clsid",$false)
                $present=$null -ne $tip
                $rows=[System.Collections.Generic.List[object]]::new()
                if($present){try{Read-ProductTipNode $tip '.' 0 $rows}finally{$tip.Dispose()}}
                [pscustomobject][ordered]@{View=$viewName;ComShadow=$false;TipPresent=$present;Nodes=$rows.ToArray()}
            }finally{$user.Dispose()}
        })
        $canonical=ConvertTo-Json -InputObject $snapshot -Depth 12 -Compress
        if($canonical.Length -gt 12000){throw 'Product TIP evidence serialization exceeds bound'}
        Write-Host ("PRODUCT_HKCU_TIP_SHAPE "+$stage+" "+$canonical)
        return $canonical
    }

    $null=Get-CurrentProductTipEvidence 'INITIAL'
    $originalList=Get-WinUserLanguageList
    $original=Get-FullSnapshot
    if(ContainsProduct $original){throw 'Existing product in fresh fixture profile'}
    $enableAttempt=$false
    try {
        $fixture=New-WinUserLanguageList -Language 'en-US'
        $fixture.Add('zh-CN')
        foreach($entry in $fixture) {
            for($i=$entry.InputMethodTips.Count-1;$i -ge 0;$i--){
                if([string]::Equals($entry.InputMethodTips[$i],$fixedTip,[StringComparison]::OrdinalIgnoreCase)){
                    $entry.InputMethodTips.RemoveAt($i)
                }
            }
        }
        # Explicit setup of the disposable account only. Not a production write path.
        Set-WinUserLanguageList -LanguageList $fixture -Force
        $before=Get-FullSnapshot
        $null=Get-CurrentProductTipEvidence 'BEFORE_APPEND'
        if(ContainsProduct $before){throw 'Fixture prep did not remove product'}
        $plan=New-UserTipPlan -Snapshot $before -RegistrationVerified $true
        if($plan.Status -cne 'AppendPlanned' -or $before.Languages.Count -lt 2){throw 'Unexpected standard fixture plan'}
        $existing=@($before.Languages[$plan.TargetIndex].InputMethodTips)
        if($existing.Count -eq 0){throw 'Need existing Chinese input method'}
        $expected=(FullJson $before)|ConvertFrom-Json
        $expected.Languages[$plan.TargetIndex].InputMethodTips=@($existing)+@($fixedTip)
        $adapter=[pscustomobject]@{Root=$PSScriptRoot;Calls=0}
        $adapter|Add-Member ScriptMethod IsRegistrationVerified {
            Assert-RegisteredProduct Registry64 (Join-Path $this.Root 'payload/weaselx64.dll')
            Assert-RegisteredProduct Registry32 (Join-Path $this.Root 'payload/weasel.dll')
            return $true
        }
        $adapter|Add-Member ScriptMethod ReadSnapshot {return (Get-HagemiFullLanguageSnapshot)}
        $adapter|Add-Member ScriptMethod AppendFixedProductTip {
            $this.Calls++
            return [HagemiImeTargetedTip.Native]::AppendFixedProductTip()
        }
        $enableAttempt=$true
        $result=Invoke-HagemiTargetedUserTip -Adapter $adapter
        if($result.Status -cne 'Appended' -or -not $result.Success -or
           $adapter.Calls -ne 1 -or -not (EqualSnapshot (Get-FullSnapshot) $expected)){
            throw ('Targeted adapter first call failed: '+$result.Status)
        }
        $after=Get-FullSnapshot
        $afterRegistry=Get-CurrentProductTipEvidence 'AFTER_APPEND'
        $again=Invoke-HagemiTargetedUserTip -Adapter $adapter
        if($again.Status -cne 'AlreadyPresent' -or -not $again.Success -or $again.NativeAttempted -or
           $adapter.Calls -ne 1 -or -not (EqualSnapshot (Get-FullSnapshot) $after)){
            throw 'Idempotent state did not hold'
        }
        $repeatRegistry=Get-CurrentProductTipEvidence 'AFTER_IDEMPOTENT'
        if(-not [string]::Equals($repeatRegistry,$afterRegistry,[StringComparison]::Ordinal)){throw 'Product metadata drift after idempotent call'}
        Write-Host 'Actual standard-user target-only append, complete list/default preserved, idempotence PASS'
    } finally {
        $errors=@()
        if($enableAttempt){
            try{if(-not [HagemiTipFixture.InputApi]::Change($apiTip,0x80)){throw 'Targeted remove failed'}}catch{$errors+=($_.Exception.Message)}
        }
        try{$null=Get-CurrentProductTipEvidence 'AFTER_TARGETED_REMOVAL'}catch{$errors+=($_.Exception.Message)}
        try {
            if(-not (EqualSnapshot (Get-FullSnapshot) $original)){Set-WinUserLanguageList -LanguageList $originalList -Force}
            if(-not (EqualSnapshot (Get-FullSnapshot) $original)){throw 'Original test user state not restored'}
            $null=Get-CurrentProductTipEvidence 'AFTER_LANGUAGE_RESTORE'
        }catch{$errors+=($_.Exception.Message)}
        if($errors.Count){throw ('Standard fixture cleanup failed: '+($errors -join '; '))}
    }
    Write-Host 'Standard fixture original language metadata/default restored PASS'
    # Output marker last, only after actual API and restoration assertions pass.
    Write-Host 'STANDARD_USER_TIP_PROBE_PASS'
} catch {
    Write-Host ('STANDARD_USER_TIP_PROBE_FAILED: '+$_.Exception.Message)
    throw
} finally {Stop-Transcript | Out-Null}
