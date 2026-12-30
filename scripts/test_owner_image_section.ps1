# Hosted-only exact same-generation SEC_IMAGE occupation and removal scenario.
param([Parameter(Mandatory=$true)][ValidatePattern('^[0-9a-f]{64}$')][string]$ManifestDigest,
      [switch]$OwnerLauncherTrial,[ValidatePattern('^[0-9a-f]{64}$')][string]$ExpectedSetupDigest)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME'){throw 'Disposable hosted runner required'}
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 PowerShell 5.1 required'}
if(-not $OwnerLauncherTrial -or ($env:GITHUB_REF_NAME -cne 'ai/HAGEMI-IME-099-IMAGE-SECTION-RECOVERY' -and $env:GITHUB_HEAD_REF -cne 'ai/HAGEMI-IME-099-IMAGE-SECTION-RECOVERY')){throw 'Exact image section hosted branch required'}
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if(-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted parent requires administrator token'}
}finally{$identity.Dispose()}
if(-not $ExpectedSetupDigest){throw 'Owner trial requires exact setup binary digest'}
$setup=Join-Path $env:RUNNER_TEMP 'hagemi-089-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
$program=[Environment]::GetFolderPath('ProgramFiles')
$product=Join-Path $program 'HagemiIME'
$marker=Join-Path $product 'runtime-ready.v1'
$active=Join-Path $product 'active'
if(Test-Path -LiteralPath $product){throw 'Product root preexists; refusing fixture'}
foreach($f in @($setup)){
    $item=Get-Item -LiteralPath $f -Force
    if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Invalid fixture input'}
}
# Observe the same product-only dual-view COM/TIP keys as the historical owner test.
function Assert-OwnerRegistrationAbsent {
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
        foreach($hive in @([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryHive]::CurrentUser)){
            $key=[Microsoft.Win32.RegistryKey]::OpenBaseKey($hive,$view)
            try{
                foreach($path in @("Software\Classes\CLSID\$clsid","Software\Microsoft\CTF\TIP\$clsid")){
                    $existing=$key.OpenSubKey($path)
                    if($null -ne $existing){$existing.Dispose();throw 'Unexpected product registration'}
                }
            }finally{$key.Dispose()}
        }
    }
}
function Assert-OwnerSetupDigest {
    if($OwnerLauncherTrial -and (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ExpectedSetupDigest){throw 'Owner trial setup digest mismatch'}
}
function Setup([string]$verb,[int]$Expected=0){
    Assert-OwnerSetupDigest
    if($OwnerLauncherTrial){
        $si=[Diagnostics.ProcessStartInfo]::new()
        $si.FileName=$setup;$si.Arguments=$verb;$si.UseShellExecute=$false
        $si.WorkingDirectory=Split-Path -Parent $setup
        foreach($key in @('GITHUB_ACTIONS','RUNNER_ENVIRONMENT','RUNNER_OS','GITHUB_REPOSITORY')){
            [void]$si.EnvironmentVariables.Remove($key)
        }
        $p=[Diagnostics.Process]::Start($si)
    }else{$p=Start-Process -FilePath $setup -ArgumentList $verb -PassThru}
    try{
        if(-not $p.WaitForExit(180000)){$p.Kill();$p.WaitForExit();throw 'Owned setup timeout'}
        $exit=$p.ExitCode
        if($Expected -ne -1 -and $exit -ne $Expected){throw "Native setup $verb exit $exit, expected $Expected"}
    }finally{$p.Dispose()}
    Assert-OwnerSetupDigest
    if($Expected -eq -1){return $exit}
}
function Assert-LockedPayload([switch]$Parked) {
    $slot=if($Parked){Join-Path $product 'parked'}else{$active}
    $reference=Join-Path $env:RUNNER_TEMP 'hagemi-087-evidence/generation.manifest'
    if((Get-FileHash -LiteralPath $reference -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ManifestDigest -or
       (Get-FileHash -LiteralPath (Join-Path $slot 'generation.manifest') -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ManifestDigest){throw 'Locked test manifest mismatch'}
    $rows=@(Get-Content -LiteralPath $reference)
    if($rows.Count -ne 92 -or $rows[0] -cne 'HAGEMI-GENERATION-1'){throw 'Locked test manifest header/count'}
    $expected=@('generation.manifest')
    foreach($row in $rows[1..91]){
        $part=$row -split "`t"
        if($part.Count -ne 3 -or $part[0] -cnotmatch '^[0-9a-f]{64}$' -or
           $part[1] -cnotmatch '^[1-9][0-9]*$' -or
           $part[2] -cnotmatch '^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$' -or
           @($part[2] -split '/' | Where-Object {$_ -in @('.','..')}).Count){throw 'Locked test invalid manifest row'}
        $path=Join-Path $slot $part[2]
        $current=$slot
        foreach($segment in $part[2] -split '/'){
            $current=Join-Path $current $segment
            if((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Locked test linked member'}
        }
        $item=Get-Item -LiteralPath $path -Force
        if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           $item.Length -ne [uint64]$part[1] -or
           (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() -cne $part[0]){throw 'Locked test member mismatch'}
        $expected+=$part[2]
    }
    $actual=@(Get-ChildItem -LiteralPath $slot -Recurse -Force)
    if(@($actual | Where-Object {$_.Attributes -band [IO.FileAttributes]::ReparsePoint}).Count){throw 'Locked test unexpected reparse point'}
    $files=@($actual | Where-Object {-not $_.PSIsContainer} | ForEach-Object {$_.FullName.Substring($slot.Length+1).Replace('\','/')})
    if($files.Count -ne 92 -or @(Compare-Object $expected $files -CaseSensitive).Count){throw 'Locked test inventory mismatch'}
    $other=if($Parked){'active'}else{'parked'}
    foreach($leaf in @($other,'staged','.incoming-copy')){
        if(Test-Path -LiteralPath (Join-Path $product $leaf)){throw 'Locked test transient residue'}
    }
    if($Parked){if(Test-Path -LiteralPath $marker){throw 'Pending cleanup readiness marker present'}}
    elseif([IO.File]::ReadAllText($marker,[Text.Encoding]::ASCII) -cne ("HAGEMI-RUNTIME-READY-1`n"+$ManifestDigest+"`n")){throw 'Locked test readiness mismatch'}
}
function Assert-LockedRegistration {
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    $profile='{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
    $languages=@('0x00000404','0x00000804','0x00000c04','0x00001004','0x00001404')
    foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
        $machine=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,$view)
        $user=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser,$view)
        try{
            $com="Software\Classes\CLSID\$clsid"
            $tip="Software\Microsoft\CTF\TIP\$clsid"
            foreach($path in @($com,$tip)){
                $shadow=$user.OpenSubKey($path)
                if($null -ne $shadow){$shadow.Dispose();throw 'Locked test unexpected user shadow'}
            }
            $server=$machine.OpenSubKey("$com\InprocServer32")
            $lr=$machine.OpenSubKey("$tip\LanguageProfile")
            try{
                $dll=if($view -eq [Microsoft.Win32.RegistryView]::Registry64){'x64\HagemiIMEx64.dll'}else{'x86\HagemiIME.dll'}
                if($null -eq $server -or $null -eq $lr -or
                   [string]$server.GetValue('') -ine (Join-Path $active $dll) -or
                   [string]$server.GetValue('ThreadingModel') -cne 'Apartment' -or
                   @(Compare-Object $languages @($lr.GetSubKeyNames()) -CaseSensitive).Count){throw 'Locked test registration mismatch'}
                foreach($lang in $languages){
                    $key=$lr.OpenSubKey($lang)
                    try{
                        if($null -eq $key -or @(Compare-Object @($profile) @($key.GetSubKeyNames()) -CaseSensitive).Count){throw 'Locked test profile mismatch'}
                        $leaf=$key.OpenSubKey($profile)
                        try{if($null -eq $leaf -or $leaf.SubKeyCount -ne 0){throw 'Locked test profile leaf mismatch'}}finally{if($null -ne $leaf){$leaf.Dispose()}}
                    }finally{if($null -ne $key){$key.Dispose()}}
                }
            }finally{if($null -ne $server){$server.Dispose()};if($null -ne $lr){$lr.Dispose()}}
        }finally{$machine.Dispose();$user.Dispose()}
    }
}

# Map an authentic image without loading imports or executing DllMain. Closing
# both handles leaves only the mapped SEC_IMAGE view, unlike the #098 denial handle.
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class HagemiImageSection {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  static extern SafeFileHandle CreateFileW(string name,uint access,uint share,IntPtr security,uint creation,uint flags,IntPtr template);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  static extern SafeFileHandle CreateFileMappingW(SafeFileHandle file,IntPtr security,uint protection,uint high,uint low,string name);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern IntPtr MapViewOfFile(SafeFileHandle mapping,uint access,uint high,uint low,UIntPtr bytes);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool UnmapViewOfFile(IntPtr view);
  [StructLayout(LayoutKind.Sequential)]
  struct Mbi { public IntPtr BaseAddress,AllocationBase; public uint AllocationProtect; public UIntPtr RegionSize; public uint State,Protect,Type; }
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern UIntPtr VirtualQuery(IntPtr address,out Mbi info,UIntPtr size);
  public static IntPtr Open(string path) {
    using(var f=CreateFileW(path,0x80000000,7,IntPtr.Zero,3,0x00200000,IntPtr.Zero)){
      if(f.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
      using(var m=CreateFileMappingW(f,IntPtr.Zero,0x01000002,0,0,null)){
        if(m.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
        var v=MapViewOfFile(m,4,0,0,UIntPtr.Zero);
        if(v==IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());
        try { Verify(v); return v; } catch { UnmapViewOfFile(v); throw; }
      }
    }
  }
  public static void Verify(IntPtr v) {
    Mbi i;
    if(VirtualQuery(v,out i,new UIntPtr((uint)Marshal.SizeOf(typeof(Mbi))))==UIntPtr.Zero
       || i.Type!=0x01000000 || i.AllocationBase!=v || Marshal.ReadInt16(v)!=0x5a4d)
      throw new InvalidOperationException("MEM_IMAGE view not verified");
  }
  public static void Close(IntPtr v) {if(!UnmapViewOfFile(v))throw new Win32Exception(Marshal.GetLastWin32Error());}
}
'@
function Require-Journal([int]$Code,[string]$PreviousNonce) {
    $j=@(Get-Content -LiteralPath (Join-Path $product 'journal.v1'))
    if($j.Count -ne 8 -or $j[0] -cne 'HAGEMI-INSTALL-JOURNAL-1' -or $j[1] -cne 'r' -or
       $j[5] -cnotmatch '^[0-9a-f]{32}$' -or $j[6] -cne $ManifestDigest -or $j[7] -cne '-'){throw 'Image exact removal journal mismatch'}
    if($Code -eq 5){
        if($j[2] -cne 'b' -or $j[3] -cne 'b' -or $j[4] -cne '0' -or $j[5] -ceq $PreviousNonce){throw 'Image reverted journal mismatch'}
        Assert-LockedPayload
        Assert-LockedRegistration
    }elseif($Code -eq 6){
        if($j[2] -cne 'f' -or $j[3] -cne 'c' -or $j[4] -cne '2'){throw 'Image pending journal mismatch'}
        Assert-LockedPayload -Parked
        Assert-OwnerRegistrationAbsent
    }else {
        Write-Host "Image unexpected journal direction=$($j[2]) phase=$($j[3]) completed=$($j[4])"
        foreach($slot in @('active','parked')){
            $path=Join-Path $product $slot
            if(Test-Path -LiteralPath $path){Write-Host "Image diagnostic slot=$slot files=$(@(Get-ChildItem -LiteralPath $path -Recurse -File -Force).Count)"}
        }
        throw "Unexpected image occupation exit=$Code"
    }
    return $j[5]
}
Assert-OwnerRegistrationAbsent
Setup '--verify-payload'
Setup '--install'
Assert-LockedPayload
Assert-LockedRegistration
$journal=Join-Path $product 'journal.v1'
$old=@(Get-Content -LiteralPath $journal)
if($old.Count -ne 8 -or $old[0] -cne 'HAGEMI-INSTALL-JOURNAL-1' -or $old[5] -cnotmatch '^[0-9a-f]{32}$'){throw 'Image prior journal invalid'}
$dll=Join-Path $active 'x64\HagemiIMEx64.dll'
$dllHash=(Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant()
$view=[HagemiImageSection]::Open($dll)
try{
    [HagemiImageSection]::Verify($view)
    Write-Host 'Actual x64 SEC_IMAGE MEM_IMAGE verified; only mapped view retained'
    $code=Setup '--uninstall' -1
    [HagemiImageSection]::Verify($view)
    Write-Host "Actual image-section uninstall exit=$code"
    $nonce=Require-Journal $code $old[5]
    if($nonce -ceq $old[5]){throw 'Image removal journal nonce not advanced'}
    $journalHash=(Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash
    if($code -eq 6){
        Setup '--install' 4
        [HagemiImageSection]::Verify($view)
        if((Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash -cne $journalHash){throw 'Pending install changed removal journal'}
        Assert-LockedPayload -Parked
        Assert-OwnerRegistrationAbsent
        if(@(Get-ChildItem -LiteralPath $program -Directory -Filter 'HagemiIME.Payload-*').Count){throw 'Pending install extracted source'}
        Write-Host 'Actual mapped pending install refused without residue PASS'
    }
    $retry=Setup '--uninstall' -1
    [HagemiImageSection]::Verify($view)
    Write-Host "Actual image-section mapped retry exit=$retry"
    if($retry -ne $code){throw 'Mapped retry exit changed'}
    $last=Require-Journal $retry $nonce
    if($code -eq 6 -and ($last -cne $nonce -or (Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash -cne $journalHash)){throw 'Pending retry mutated committed journal'}
}finally{[HagemiImageSection]::Close($view)}
Setup '--uninstall'
Assert-OwnerRegistrationAbsent
foreach($leaf in @('active','parked','staged','.incoming-copy','runtime-ready.v1')){
    if(Test-Path -LiteralPath (Join-Path $product $leaf)){throw 'Image release cleanup residue'}
}
if(@(Get-ChildItem -LiteralPath $program -Directory -Filter 'HagemiIME.Payload-*').Count){throw 'Image release source residue'}
$terminal=@(Get-Content -LiteralPath $journal)
if($terminal.Count -ne 8 -or $terminal[0] -cne 'HAGEMI-INSTALL-JOURNAL-1' -or $terminal[1] -cne 'r' -or
   $terminal[2] -cne 'f' -or $terminal[3] -cne 'c' -or $terminal[4] -cne '2' -or $terminal[5] -cnotmatch '^[0-9a-f]{32}$' -or
   ($code -eq 5 -and $terminal[5] -ceq $last) -or ($code -eq 6 -and $terminal[5] -cne $last) -or
   $terminal[6] -cne $ManifestDigest -or $terminal[7] -cne '-'){throw 'Image release committed journal mismatch'}
$outcome=if($code -eq 5){'reverted'}else{'committed_cleanup_pending'}
$report=[ordered]@{scope='hosted_owner_91_x64_image_section';review_commit=$env:GITHUB_SHA;manifest_sha256=$ManifestDigest;setup_sha256=$ExpectedSetupDigest;architecture='x64';dll_sha256=$dllHash;exit_code=$code;retry_exit_code=$retry;outcome=$outcome;mem_image_verified=$true;all_91_members_unchanged=$true;retry_preserved=$true;removal_after_unmap=$true;all_generation_slots_absent=$true;both_registry_views_absent=$true;production_release_ready=$false;reboot_verified=$false}
$out=Join-Path $env:RUNNER_TEMP 'hagemi-087-evidence/image-section.json'
if(Test-Path -LiteralPath $out){throw 'Image evidence already exists'}
[IO.File]::WriteAllText($out,($report|ConvertTo-Json -Compress)+[Environment]::NewLine,[Text.UTF8Encoding]::new($false))
Write-Host "Actual x64 MEM_IMAGE $outcome repeat, unmap, removal 91/91 PASS"
