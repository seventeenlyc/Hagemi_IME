# Hosted fixture only; never call on an actual user's PC.
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
    $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME') {
    throw 'Disposable hosted Windows fixture required'
}
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ($root -cne (Resolve-Path $env:GITHUB_WORKSPACE).Path) { throw 'Wrong workspace' }
if (-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5) { throw 'x64 Windows PowerShell 5.1 required for International cmdlets' }
Import-Module International -ErrorAction Stop
. (Join-Path $root 'scripts/ensure_user_tip.ps1')
$fixedTip='0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
if (-not [string]::Equals((Get-HagemiProductTip),$fixedTip,[StringComparison]::Ordinal)) { throw 'Independent product identity mismatch' }
$apiTip='0x'+$fixedTip
$archive=Join-Path $env:RUNNER_TEMP 'hagemi-tip-artifact/HagemiIME-preview-3b7ac90c35f3-windows-x86-x64.zip'
$expectedSha='bfe50e5436e17dceefc66c3ac31be95297aee1a05a682052efe1bd4c2e7ebffc'
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash.ToLowerInvariant() -cne $expectedSha) {
    throw 'Pinned preview archive digest mismatch'
}
$work=Join-Path $env:RUNNER_TEMP ('hagemi-tip-probe-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
Expand-Archive -LiteralPath $archive -DestinationPath $work
$manifest=Get-Content -LiteralPath (Join-Path $work 'BUILD_INFO.json') -Raw | ConvertFrom-Json
if ($manifest.commit -cne '3b7ac90c35f3ecc7b9de6d1f88fae5b425ec92bbb051a55f780b868b537f4087' -or
    $manifest.installation_performed -isnot [bool] -or $manifest.installation_performed) { throw 'Unexpected preview manifest' }
foreach ($entry in $manifest.file_sha256.PSObject.Properties) {
    $p=Join-Path $work $entry.Name
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $p).Hash.ToLowerInvariant() -cne $entry.Value) {
        throw "Mismatched pinned member: $($entry.Name)"
    }
}
Write-Host 'Verified pinned preview archive and every recorded member'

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
foreach($badTip in @(
    '0x0409:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}',
    '0x0804:{00000000-0000-0000-0000-000000000000}{3B9B8B30-8275-5BD1-93E0-4137ED124492}',
    '0x0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{00000000-0000-0000-0000-000000000000}'
)){
    $rejected=$false
    try{[void][HagemiTipFixture.InputApi]::Change($badTip,0)}
    catch [System.Management.Automation.MethodInvocationException]{
        if($_.Exception.InnerException -is [ArgumentException]){$rejected=$true}else{throw}
    }
    if(-not $rejected){throw 'Invalid fixture product identity not rejected'}
}
if([HagemiTipFixture.InputApi]::NativeCalls -ne 0){throw 'Invalid identity called native API'}
Write-Host 'Independent identity mismatch cases rejected before native invocation PASS'
function Get-Override {
    $value=Get-WinDefaultInputMethodOverride
    if ($null -eq $value) { return $null }
    return [string]$value.InputMethodTip
}
function Get-FullSnapshot {
    $items=@(
        foreach($entry in (Get-WinUserLanguageList)){
            $fields=[ordered]@{}
            foreach($prop in $entry.PSObject.Properties){
                if($prop.Name -ceq 'InputMethodTips'){ $fields[$prop.Name]=@($prop.Value) }
                else { $fields[$prop.Name]=$prop.Value }
            }
            [pscustomobject]$fields
        }
    )
    return [pscustomobject]@{DefaultTip=(Get-Override); Languages=$items}
}
function FullJson($value){ return ($value | ConvertTo-Json -Depth 12 -Compress) }
function EqualSnapshot($left,$right){return [string]::Equals((FullJson $left),(FullJson $right),[StringComparison]::Ordinal)}
function ContainsProduct($snap){
    foreach($entry in $snap.Languages){
        foreach($tip in $entry.InputMethodTips){
            if([string]::Equals($tip,$fixedTip,[StringComparison]::OrdinalIgnoreCase)){return $true}
        }
    }
    return $false
}
function Get-ProductRegistryState {
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    foreach($hive in @('LocalMachine','CurrentUser')){
        foreach($view in @('Registry64','Registry32')){
            $key=[Microsoft.Win32.RegistryKey]::OpenBaseKey(
               [Microsoft.Win32.RegistryHive]$hive,[Microsoft.Win32.RegistryView]$view)
            try {
                foreach($path in @("Software\Classes\CLSID\$clsid","Software\Microsoft\CTF\TIP\$clsid")){
                    $found=$key.OpenSubKey($path)
                    if($null -ne $found){
                        try { "$hive/$view/$path subkeys=$($found.GetSubKeyNames() -join ',') values=$($found.GetValueNames() -join ',')" }
                        finally {$found.Dispose()}
                    }
                }
            } finally {$key.Dispose()}
        }
    }
}
function Show-ProductState([string]$stage){
    $state=@(Get-ProductRegistryState)
    if($state.Count -eq 0){Write-Host "$stage : owned registration absent"}
    else{foreach($item in $state){Write-Host "$stage : $item"}}
}
function AssertProductAbsent {
    $state=@(Get-ProductRegistryState)
    if($state.Count -ne 0){throw ('Unexpected product registration: '+($state -join '; '))}
}
function Assert-RegisteredProduct([string]$view,[string]$dll){
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    $profile='{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
    $machine=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$view)
    try {
        $com=$machine.OpenSubKey("Software\Classes\CLSID\$clsid\InprocServer32")
        if($null -eq $com){throw "Missing product COM registration in $view"}
        try{
            if([string]$com.GetValue('ThreadingModel') -cne 'Apartment' -or
               -not [string]::Equals([IO.Path]::GetFullPath([string]$com.GetValue('')),[IO.Path]::GetFullPath($dll),[StringComparison]::OrdinalIgnoreCase)){
               throw "Unexpected product COM registration in $view"
            }
        }finally{$com.Dispose()}
        $tip=$machine.OpenSubKey("Software\Microsoft\CTF\TIP\$clsid\LanguageProfile\0x00000804\$profile")
        if($null -eq $tip){throw "Missing product language profile in $view"}
        $tip.Dispose()
    }finally{$machine.Dispose()}
}
function RunReg([string]$exe,[string]$dll,[bool]$remove){
    $argsList=if($remove){@('/u','/s',$dll)}else{@('/s',$dll)}
    $argLine=($argsList | ForEach-Object {'"'+[string]$_+'"'}) -join ' '
    $p=Start-Process -FilePath $exe -ArgumentList $argLine -PassThru
    try{
        if(-not $p.WaitForExit(30000)){ $p.Kill(); throw 'Fixture registration timeout' }
        if($p.ExitCode -ne 0){throw "Fixture registration exit $($p.ExitCode)"}
    } finally {$p.Dispose()}
}
# Fixture state is the disposable runner's current account only.
$originalList=Get-WinUserLanguageList
$original=Get-FullSnapshot
if (ContainsProduct $original) {throw 'Existing product TIP refused'}
AssertProductAbsent
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try {
    $administrator=([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    Write-Host "Fixture account administrator group enabled: $administrator; ordinary-user token not proven"
} finally {$identity.Dispose()}
$reg64=Join-Path $env:WINDIR 'System32/regsvr32.exe'
$reg32=Join-Path $env:WINDIR 'SysWOW64/regsvr32.exe'
$dll64=Join-Path $work 'weaselx64.dll'
$dll32=Join-Path $work 'weasel.dll'
$env:TEXTSERVICE_PROFILE='hans'
$env:HAGEMI_LOCAL_MOCK_PREVIEW='0'
function Restore-OriginalListBeforeUnregister {
    if(-not (EqualSnapshot (Get-FullSnapshot) $original)){
        Set-WinUserLanguageList -LanguageList $originalList -Force
    }
    if(-not (EqualSnapshot (Get-FullSnapshot) $original)){throw 'Fixture original language list or default override not restored before unregister'}
    Show-ProductState 'after fixture list restore, before unregister'
}
function Assert-OriginalAfterUnregister {
    Show-ProductState 'after both unregister operations, before final language read'
    if(-not (EqualSnapshot (Get-FullSnapshot) $original)){throw 'Fixture original language list or default override drifted after unregister'}
    Show-ProductState 'after final language read'
    AssertProductAbsent
}
# Explicit negative cleanup case: registration succeeds, then initialization aborts.
$failureAttempt64=$false;$failureAttempt32=$false;$controlled=$false
try{
    $failureAttempt64=$true;RunReg $reg64 $dll64 $false
    $failureAttempt32=$true;RunReg $reg32 $dll32 $false
    Assert-RegisteredProduct Registry64 $dll64
    Assert-RegisteredProduct Registry32 $dll32
    throw 'Controlled registration-complete fixture failure'
}catch{
    if($_.Exception.Message -ceq 'Controlled registration-complete fixture failure'){$controlled=$true}
    else{throw}
}finally{
    $errors=@()
    try{Restore-OriginalListBeforeUnregister}catch{$errors+=($_.Exception.Message)}
    if($failureAttempt32){try{RunReg $reg32 $dll32 $true}catch{$errors+=($_.Exception.Message)}}
    if($failureAttempt64){try{RunReg $reg64 $dll64 $true}catch{$errors+=($_.Exception.Message)}}
    try{Assert-OriginalAfterUnregister}catch{$errors+=($_.Exception.Message)}
    if($errors.Count){throw ('Controlled cleanup failed: '+($errors -join '; '))}
}
if(-not $controlled){throw 'Negative cleanup did not reach controlled failure'}
Write-Host 'Controlled failure immediately after registration restored original state PASS'
$regAttempt64=$false;$regAttempt32=$false;$enableAttempt=$false
try {
    $regAttempt64=$true;RunReg $reg64 $dll64 $false
    $regAttempt32=$true;RunReg $reg32 $dll32 $false
    Assert-RegisteredProduct Registry64 $dll64
    Assert-RegisteredProduct Registry32 $dll32
    Write-Host "Exact dual-view COM/TIP registration PASS"
    $fixture=New-WinUserLanguageList -Language 'en-US'
    $fixture.Add('zh-CN')
    foreach($entry in $fixture){
        for($i=$entry.InputMethodTips.Count-1;$i -ge 0;$i--){
            if([string]::Equals($entry.InputMethodTips[$i],$fixedTip,[StringComparison]::OrdinalIgnoreCase)){
                $entry.InputMethodTips.RemoveAt($i)
            }
        }
    }
    # This full-list setter is exclusively fixture preparation, never the proposed product adapter.
    Set-WinUserLanguageList -LanguageList $fixture -Force
    $before=Get-FullSnapshot
    if(ContainsProduct $before){throw 'Fixture failed to remove product before probe'}
    $plan=New-UserTipPlan -Snapshot $before -RegistrationVerified $true
    if($plan.Status -cne 'AppendPlanned'){throw "Unexpected fixture planner status $($plan.Status)"}
    if($before.Languages.Count -lt 2){throw 'Fixture must retain multiple languages'}
    $existingTips=@($before.Languages[$plan.TargetIndex].InputMethodTips)
    if($existingTips.Count -eq 0){throw 'Fixture requires an existing Chinese input method'}
    $expect=(FullJson $before)|ConvertFrom-Json
    $expect.Languages[$plan.TargetIndex].InputMethodTips=@($existingTips)+@($fixedTip)
    $enableAttempt=$true
    # Single fixed product only. flags=0: no default, no cleanup, no other TIPs.
    $ok=[HagemiTipFixture.InputApi]::Change($apiTip,0)
    if(-not $ok -or [HagemiTipFixture.InputApi]::NativeCalls -ne 1){throw 'InstallLayoutOrTip returned FALSE or unexpected invocation count'}
    $after=$null;$verified=$false
    for($i=0;$i -lt 20;$i++){
        $after=Get-FullSnapshot
        if(EqualSnapshot $after $expect){$verified=$true;break}
        Start-Sleep -Milliseconds 250
    }
    if(-not $verified){
        Write-Host ('Fixture expected: '+(FullJson $expect))
        Write-Host ('Fixture actual: '+(FullJson $after))
        throw 'Native TIP enable did not preserve full exact list/default or did not append'
    }
    Write-Host 'Actual target-only InstallLayoutOrTip append, complete language metadata and default retained PASS'
    $again=New-UserTipPlan -Snapshot $after -RegistrationVerified $true
    if($again.Status -cne 'AlreadyPresent' -or $again.ShouldWrite){throw 'Idempotence failed'}
    if(-not (EqualSnapshot (Get-FullSnapshot) $after)){throw 'Idempotent read-only state drifted'}
    Write-Host 'AlreadyPresent no second API call PASS'
    # Missing language is a no-write decision; test on a synthetic snapshot.
    $missing=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='en-US';InputMethodTips=@('0409:00000409')})}
    if((New-UserTipPlan $missing $true).Status -cne 'MissingSimplifiedChinese'){throw 'Missing entry did not refuse'}
    Write-Host 'Missing Chinese no-write planner PASS'
} finally {
    $failures=@()
    if($enableAttempt){
        try { if(-not [HagemiTipFixture.InputApi]::Change($apiTip,0x80)){throw 'Owned profile cleanup returned FALSE'} }
        catch {$failures+=($_.Exception.Message)}
    }
    try{Show-ProductState 'after targeted disable'}catch{$failures+=($_.Exception.Message)}
    try{Restore-OriginalListBeforeUnregister}catch{$failures+=($_.Exception.Message)}
    if($regAttempt32){try{RunReg $reg32 $dll32 $true;Show-ProductState 'after x86 unregister'}catch{$failures+=($_.Exception.Message)}}
    if($regAttempt64){try{RunReg $reg64 $dll64 $true;Show-ProductState 'after x64 unregister'}catch{$failures+=($_.Exception.Message)}}
    try{Assert-OriginalAfterUnregister}catch{$failures+=($_.Exception.Message)}
    if($failures.Count){throw ('Fixture cleanup failed: '+($failures -join '; '))}
    Write-Host 'Fixture list restored and both product registry views absent PASS'
}
Write-Host 'Hosted native API evidence only; Medium IL, physical Win+Space, and real first-run remain unverified'
