param(
  [Parameter(Mandatory=$true)][string]$Setup,
  [Parameter(Mandatory=$true)][string]$Manifest,
  [Parameter(Mandatory=$true)][ValidateSet('Debug','Release')][string]$Config,
  [ValidateSet('Historical','FirstRunCandidate')][string]$PayloadProfile='Historical'
)
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME') {
  throw 'Only the disposable hosted Windows test runner is permitted'
}
$admin=[Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if(-not $admin.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted test needs administrator token'}
$program=[Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)
$root=Join-Path $program 'HagemiIME'
$active=Join-Path $root 'active'
$knownDigest=if($PayloadProfile -ceq 'FirstRunCandidate'){'0a164bde73159f73f14b14b343135afeef69c85235a8947190c6c95931abbbad'}else{'22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257'}
$memberCount=if($PayloadProfile -ceq 'FirstRunCandidate'){89}else{85}
$completeCount=$memberCount+1
$readyPath=Join-Path $root 'runtime-ready.v1'
$fixedModules=@('initialize_rime_defaults.ps1','ensure_user_tip.ps1','enable_user_tip_targeted.ps1','user_tip_targeted_windows.ps1')
$clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
$profile='{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
$languages=@('0x00000404','0x00000804','0x00000c04','0x00001004','0x00001404')
$comKey="Software\Classes\CLSID\$clsid"
$tipKey="Software\Microsoft\CTF\TIP\$clsid"
$weaselRoot=Join-Path $program 'Rime'
$weaselMarker=Join-Path $weaselRoot 'weasel-0.18.0/fixture-keep.txt'
$userRoot=Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ApplicationData)) 'HagemiIME'
$userMarker=Join-Path $userRoot 'Rime/fixture-keep.txt'
function Invoke-Setup([string[]]$SetupArgs,[int[]]$Expected=@(0),[switch]$PassThru,[string]$RequiredDiagnostic){
  $start=[Diagnostics.ProcessStartInfo]::new()
  $start.FileName=(Resolve-Path -LiteralPath $Setup).Path
  $start.WorkingDirectory=Split-Path $start.FileName
  $start.UseShellExecute=$false
  $start.RedirectStandardOutput=$true
  foreach($arg in $SetupArgs){[void]$start.ArgumentList.Add($arg)}
  $process=[Diagnostics.Process]::Start($start)
  try{
    $outputTask=$process.StandardOutput.ReadToEndAsync()
    if(-not $process.WaitForExit(180000)){
      $process.Kill();$process.WaitForExit();throw "Owned hosted setup timed out: $SetupArgs"
    }
    $output=$outputTask.GetAwaiter().GetResult()
    if($output){Write-Host $output.TrimEnd()}
    if($RequiredDiagnostic -and @($output -split '\r?\n' | Where-Object {$_ -ceq $RequiredDiagnostic}).Count -ne 1){
      throw 'Required native fault diagnostic was not emitted exactly once'
    }
    if($process.ExitCode -notin $Expected){throw "Setup $SetupArgs exit $($process.ExitCode) expected $Expected"}
    if($PassThru){return $process.ExitCode}
  }finally{$process.Dispose()}
}
function Assert-Registration([bool]$Installed){
  foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
    $machine=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,$view)
    $user=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser,$view)
    try {
      $us=$user.OpenSubKey($comKey);$ut=$user.OpenSubKey($tipKey)
      if($null -ne $us -or $null -ne $ut){throw 'Unexpected user shadow'}
      $cs=$machine.OpenSubKey($comKey);$ts=$machine.OpenSubKey($tipKey)
      try{
        if($Installed){
          if($null -eq $cs -or $null -eq $ts){throw "Missing product registration $view"}
          $inproc=$cs.OpenSubKey('InprocServer32')
          $languageRoot=$ts.OpenSubKey("LanguageProfile")
          try{
            $dll=if($view -eq [Microsoft.Win32.RegistryView]::Registry64){'x64/HagemiIMEx64.dll'}else{'x86/HagemiIME.dll'}
            if($null -eq $inproc -or $null -eq $languageRoot -or
               [string]$inproc.GetValue('') -ine (Join-Path $active $dll).Replace('/','\') -or
               [string]$inproc.GetValue('ThreadingModel') -cne 'Apartment'){
              throw "Wrong registered path/profile $view"
            }
            if(@(Compare-Object $languages @($languageRoot.GetSubKeyNames()) -CaseSensitive).Count -ne 0){
              throw "Wrong language set $view"
            }
            foreach($lang in $languages){
              $language=$languageRoot.OpenSubKey($lang)
              try{
                if($null -eq $language -or @(Compare-Object @($profile) @($language.GetSubKeyNames())).Count -ne 0){
                  throw "Wrong profile set $view $lang"
                }
                $profileKey=$language.OpenSubKey($profile)
                try{
                  if($null -eq $profileKey -or $profileKey.SubKeyCount -ne 0){throw "Wrong profile subtree"}
                }finally{if($profileKey){$profileKey.Dispose()}}
              }finally{if($language){$language.Dispose()}}
            }
          }finally{if($inproc){$inproc.Dispose()};if($languageRoot){$languageRoot.Dispose()}}
        }elseif($null -ne $cs -or $null -ne $ts){throw "Product registration residue $view"}
      }finally{if($cs){$cs.Dispose()};if($ts){$ts.Dispose()}}
    }finally{if($us){$us.Dispose()};if($ut){$ut.Dispose()};$machine.Dispose();$user.Dispose()}
  }
}
function Assert-Sentinels {
  if((Get-Content -LiteralPath $weaselMarker -Raw) -cne 'original-weasel' -or
     (Get-Content -LiteralPath $userMarker -Raw) -cne 'user-dictionary' -or
     (Get-ItemPropertyValue -LiteralPath 'HKLM:\Software\Rime\Weasel' -Name 'FixtureMarker') -cne 'original-weasel'){
    throw 'Unrelated product/user sentinel changed'
  }
}
function Assert-Payload([bool]$Ready=$true,[string]$Slot=$active) {
  $active=$Slot
  if((Get-FileHash -LiteralPath (Join-Path $active 'generation.manifest') -Algorithm SHA256).Hash.ToLowerInvariant() -cne $knownDigest){
    throw 'Installed manifest digest mismatch'
  }
  $lines=Get-Content -LiteralPath $Manifest
  if($lines.Count -ne $completeCount -or $lines[0] -cne 'HAGEMI-GENERATION-1'){throw 'Reference manifest count/header'}
  $expected=@('generation.manifest')
  foreach($line in $lines[1..$memberCount]){
    $parts=$line -split "`t"
    if($parts.Count -ne 3){throw 'Malformed manifest row'}
    $member=Join-Path $active $parts[2]
    $file=Get-Item -LiteralPath $member
    if($file.Length -ne [uint64]$parts[1] -or $file.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or
       (Get-FileHash -LiteralPath $member -Algorithm SHA256).Hash.ToLowerInvariant() -cne $parts[0]){
      throw "Installed member mismatch: $($parts[2])"
    }
    $expected+=$parts[2]
  }
  $actual=@(Get-ChildItem -LiteralPath $active -Recurse -File -Force | ForEach-Object {
    $_.FullName.Substring($active.Length+1).Replace('\','/')
  })
  if($actual.Count -ne $completeCount -or @(Compare-Object $expected $actual -CaseSensitive).Count -ne 0){
    throw 'Installed member inventory mismatch'
  }
  if($Ready -and [IO.File]::ReadAllText($readyPath,[Text.Encoding]::ASCII) -cne ("HAGEMI-RUNTIME-READY-1"+"`n"+$knownDigest+"`n")){throw 'Installed runtime-readiness mismatch'}
  if($PayloadProfile -ceq 'FirstRunCandidate'){
    $installedModules=@(Get-ChildItem -LiteralPath (Join-Path $active 'x64/first_run') -File -Force).Name
    if(@(Compare-Object $fixedModules $installedModules -CaseSensitive).Count -ne 0){throw 'First-run installed modules mismatch'}
  }
}
function Assert-Removed {
  Assert-Registration $false
  if(Test-Path -LiteralPath $readyPath){throw 'Readiness marker remained after removal'}
  foreach($leaf in @('active','parked','staged','.incoming-copy')){
    if(Test-Path -LiteralPath (Join-Path $root $leaf)){throw "Generation residue: $leaf"}
  }
  if(-not (Test-Path -LiteralPath (Join-Path $root 'journal.v1')) -or
     -not (Test-Path -LiteralPath (Join-Path $root 'hagemi-install.lock'))){
    throw 'Durable terminal/lease metadata missing'
  }
  if(@(Get-ChildItem -LiteralPath $program -Directory -Filter 'HagemiIME.Payload-*').Count -ne 0){
    throw 'Temporary payload residue'
  }
  Assert-Sentinels
}
if((Get-FileHash -LiteralPath $Manifest -Algorithm SHA256).Hash.ToLowerInvariant() -cne $knownDigest){throw 'Reference manifest digest mismatch'}
if($Config -eq 'Debug'){
  if((Test-Path -LiteralPath $root) -or (Test-Path -LiteralPath $weaselRoot) -or
     (Test-Path -LiteralPath $userRoot) -or (Test-Path -LiteralPath 'HKLM:\Software\Rime\Weasel')){
    throw 'Expected clean hosted runner; refusing pre-existing directories/registry'
  }
  New-Item -ItemType Directory -Path (Split-Path $weaselMarker), (Split-Path $userMarker) | Out-Null
  [IO.File]::WriteAllText($weaselMarker,'original-weasel')
  [IO.File]::WriteAllText($userMarker,'user-dictionary')
  New-Item -Path 'HKLM:\Software\Rime\Weasel' -Force | Out-Null
  New-ItemProperty -LiteralPath 'HKLM:\Software\Rime\Weasel' -Name 'FixtureMarker' -Value 'original-weasel' -PropertyType String | Out-Null
  Assert-Registration $false
}else{Assert-Removed}
Invoke-Setup @('--verify-payload')
Invoke-Setup @('--install','--dir=C:\arbitrary') 2
Invoke-Setup @('--unknown') 2
Assert-Registration $false
if(Test-Path -LiteralPath $active){throw 'Invalid action created active'}
Invoke-Setup @('--install')
Assert-Registration $true
Assert-Payload
Assert-Sentinels
$initialJournal=(Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash
Invoke-Setup @('--install')
if((Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -ne $initialJournal){
  throw 'Idempotent install mutated journal'
}
Assert-Registration $true
Assert-Payload
# Real installed DLL held by this independent PowerShell process. No process
# is stopped. The old image must stay whole, either untouched/reverted or
# retired with a durable committed cleanup record. Then release and retry.
$beforeRemove=Get-Content -LiteralPath (Join-Path $root 'journal.v1')
$dll=Join-Path $active 'x64/HagemiIMEx64.dll'
$hold=[IO.File]::Open($dll,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
try{
  $exit=Invoke-Setup @('--uninstall') @(4,5,6) -PassThru
  if($exit -eq 6){
    Assert-Registration $false
    Assert-Payload $false (Join-Path $root 'parked')
    if(Test-Path -LiteralPath $readyPath){throw 'Retired image advertised ready'}
  }else{
    Assert-Registration $true
    Assert-Payload
    if($exit -eq 4 -and (Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $initialJournal){
      throw 'Blocked preflight changed durable journal'
    }
  }
  if($exit -in @(5,6)){
    $afterRemove=Get-Content -LiteralPath (Join-Path $root 'journal.v1')
    $direction=if($exit -eq 5){'b'}else{'f'}
    $phase=if($exit -eq 5){'b'}else{'c'}
    $completed=if($exit -eq 5){'0'}else{'2'}
    if($afterRemove.Count -ne 8 -or $afterRemove[1] -cne 'r' -or $afterRemove[2] -cne $direction -or
       $afterRemove[3] -cne $phase -or $afterRemove[4] -cne $completed -or
       $afterRemove[5] -cnotmatch '^[0-9a-f]{32}$' -or $afterRemove[5] -ceq $beforeRemove[5] -or
       $afterRemove[6] -cne $knownDigest -or $afterRemove[7] -cne '-'){throw 'Locked active remove terminal evidence mismatch'}
  }
  Assert-Sentinels
}finally{$hold.Dispose()}
Invoke-Setup @('--uninstall')
Assert-Removed
Write-Output "Actual installed x64 DLL sharing conflict exit=$exit; exact image preserved, release and retry removed product PASS"
# Deterministic committed-removal cleanup refusal; the test-only native hold
# targets the real parked DLL and forces the exact cleanup path.
Invoke-Setup @('--install')
Assert-Payload
$env:HAGEMI_HOSTED_SETUP_HOLD_RETIRED_DLL='1'
try{Invoke-Setup @('--uninstall') 6 -RequiredDiagnostic 'Hosted fixture holds authentic retired x64 DLL without delete sharing'}finally{Remove-Item Env:HAGEMI_HOSTED_SETUP_HOLD_RETIRED_DLL}
Assert-Registration $false
$parked=Join-Path $root 'parked'
Assert-Payload $false $parked
if((Test-Path -LiteralPath $active) -or (Test-Path -LiteralPath $readyPath)){throw 'Committed removal exposed active/ready'}
$terminalHash=(Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash
$terminal=Get-Content -LiteralPath (Join-Path $root 'journal.v1')
if($terminal.Count -ne 8 -or $terminal[1] -cne 'r' -or $terminal[2] -cne 'f' -or $terminal[3] -cne 'c' -or $terminal[6] -cne $knownDigest -or $terminal[7] -cne '-'){throw 'Unproven committed remove terminal'}
$hold=[IO.File]::Open((Join-Path $parked 'x64/HagemiIMEx64.dll'),[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
try{
  Invoke-Setup @('--uninstall') 6
  Invoke-Setup @('--install') 4
  if(@(Get-ChildItem -LiteralPath $program -Directory -Filter 'HagemiIME.Payload-*').Count -ne 0){throw 'Pending cleanup extracted a new source'}
  Assert-Payload $false $parked
  if((Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $terminalHash){throw 'Retry changed journal while locked'}
}finally{$hold.Dispose()}
# Unknown content must still fail closed, and cannot erase even one member.
$unknown=Join-Path $parked 'fixture-extra.txt'
[IO.File]::WriteAllText($unknown,'unknown-retired-member')
Invoke-Setup @('--uninstall') 4
if((Get-Content -LiteralPath $unknown -Raw) -cne 'unknown-retired-member' -or
   (Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $terminalHash){throw 'Unknown content changed on refusal'}
Remove-Item -LiteralPath $unknown
Assert-Payload $false $parked
Invoke-Setup @('--uninstall')
Assert-Removed
if((Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $terminalHash){throw 'Cleanup retry changed committed journal'}
Write-Output 'Actual committed retired DLL cleanup refused/retried; unknown inventory fail-closed; exact terminal preserved PASS'
$removedJournal=(Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash
Invoke-Setup @('--uninstall')
Assert-Removed
if((Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $removedJournal){throw 'Idempotent uninstall mutated journal'}
# A remove nonce never owns an installation source, even if a matching
# complete inventory appears at the deterministic name.
$oldRecord=Get-Content -LiteralPath (Join-Path $root 'journal.v1')
if($oldRecord.Count -ne 8 -or $oldRecord[1] -cne 'r' -or $oldRecord[5] -cnotmatch '^[0-9a-f]{32}$'){throw 'Unexpected removal journal'}
$unowned=Join-Path $program ('HagemiIME.Payload-'+$oldRecord[5])
if(Test-Path -LiteralPath $unowned){throw 'Unexpected removal-nonce source preexists'}
Copy-Item -LiteralPath (Split-Path $Manifest) -Destination $unowned -Recurse
$unownedMembers=@(Get-ChildItem -LiteralPath $unowned -Recurse -File -Force)
if($unownedMembers.Count -ne $completeCount -or (Get-FileHash -LiteralPath (Join-Path $unowned 'generation.manifest') -Algorithm SHA256).Hash.ToLowerInvariant() -cne $knownDigest){throw 'Foreign fixture inventory'}
# Match the original protected source ownership and DACL, not just its names.
$dirSecurity=[Security.AccessControl.DirectorySecurity]::new()
$dirSecurity.SetSecurityDescriptorSddlForm('O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)')
$fileSecurity=[Security.AccessControl.FileSecurity]::new()
$fileSecurity.SetSecurityDescriptorSddlForm('O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)')
Set-Acl -LiteralPath $unowned -AclObject $dirSecurity
foreach($directory in @(Get-ChildItem -LiteralPath $unowned -Recurse -Directory -Force)){Set-Acl -LiteralPath $directory.FullName -AclObject $dirSecurity}
foreach($member in $unownedMembers){Set-Acl -LiteralPath $member.FullName -AclObject $fileSecurity}
$reference=Split-Path $Manifest
foreach($member in $unownedMembers){
  $relative=$member.FullName.Substring($unowned.Length+1)
  if((Get-FileHash -LiteralPath $member.FullName -Algorithm SHA256).Hash -cne
     (Get-FileHash -LiteralPath (Join-Path $reference $relative) -Algorithm SHA256).Hash){throw 'Foreign clone bytes differ'}
}
Invoke-Setup @('--install') 6
Invoke-Setup @('--uninstall') 6
if(@(Get-ChildItem -LiteralPath $unowned -Recurse -File -Force).Count -ne $completeCount){throw 'Removal nonce source was deleted'}
if((Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $removedJournal){throw 'Unowned source mutated removal journal'}
# Remove only the test-owned clone and only after retention was established.
Remove-Item -LiteralPath $unowned -Recurse
Write-Output 'Remove nonce cannot authorize cleanup despite matching source inventory'
# Real first cleanup refusal: a held file denies DELETE, leaving all 85 assets
# and manifest intact. Repeated install must report pending until the exact
# source is disposable, and must not rewrite the committed journal.
$env:HAGEMI_HOSTED_SETUP_HOLD_SOURCE='1'
try{Invoke-Setup @('--install') 6}finally{Remove-Item Env:HAGEMI_HOSTED_SETUP_HOLD_SOURCE}
Assert-Registration $true
Assert-Payload $false
# The transaction has committed, but readiness must remain unpublished
# until exact owned source cleanup succeeds.
if(Test-Path -LiteralPath $readyPath){throw 'Cleanup-pending generation became ready'}
$sourceDirs=@(Get-ChildItem -LiteralPath $program -Directory -Filter 'HagemiIME.Payload-*')
if($sourceDirs.Count -ne 1){throw 'Expected one held payload source'}
$source=$sourceDirs[0].FullName
$pendingJournal=(Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash
$members=@(Get-ChildItem -LiteralPath $source -Recurse -File -Force)
if($members.Count -ne $completeCount){throw 'Cleanup refusal deleted a member'}
$hold=[IO.File]::Open($members[0].FullName,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
try{Invoke-Setup @('--install') 6}finally{$hold.Dispose()}
if(@(Get-ChildItem -LiteralPath $source -Recurse -File -Force).Count -ne $completeCount){throw 'Repeated cleanup refusal deleted a member'}
$extra=Join-Path $source 'fixture-extra.txt'
[IO.File]::WriteAllText($extra,'preserve-extra')
Invoke-Setup @('--install') 6
if((Get-Content -LiteralPath $extra -Raw) -cne 'preserve-extra'){throw 'Unknown member deleted'}
Remove-Item -LiteralPath $extra
Invoke-Setup @('--install')
if((Test-Path -LiteralPath $source) -or (Get-FileHash -LiteralPath (Join-Path $root 'journal.v1') -Algorithm SHA256).Hash -cne $pendingJournal){throw 'Exact cleanup retry failed or mutated journal'}
Write-Output 'Actual held source and extra member rejected; exact cleanup retry succeeded with unchanged journal'

Assert-Registration $true
Assert-Payload
if(-not ('HostedSetupRegistryFixture' -as [type])){Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class HostedSetupRegistryFixture {
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
    private static extern int RegCreateKeyExW(SafeRegistryHandle parent, string name, uint reserved,
        string cls, uint options, uint access, IntPtr security, out SafeRegistryHandle result, out uint disposition);
    public static void CreateNew(SafeRegistryHandle parent, string name) {
        SafeRegistryHandle result;
        uint disposition;
        int rc = RegCreateKeyExW(parent, name, 0, null, 0, 0x20019, IntPtr.Zero, out result, out disposition);
        using(result) {
            if(rc != 0 || disposition != 1) throw new InvalidOperationException("Fixture key is not newly created");
        }
    }
}
'@
}
$machine=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]::Registry64)
$tip=$machine.OpenSubKey("$tipKey\LanguageProfile",$true)
try{
  if($tip.GetSubKeyNames() -contains '0x00000409'){throw 'Unexpected fixture language already present'}
  # The clean disposable runner, owned product root and exact preceding
  # observation exclude an existing key. Use only the new empty leaf.
  [HostedSetupRegistryFixture]::CreateNew($tip.Handle,'0x00000409')
  $bad=$tip.OpenSubKey('0x00000409')
  if($null -eq $bad){throw 'Fixture key missing'}
  if($bad.SubKeyCount -ne 0 -or $bad.ValueCount -ne 0){$bad.Dispose();throw 'Unexpected nonempty fixture language'}
  $bad.Dispose()
  $failed=$false
  try{Assert-Registration $true}catch{
    if($_.Exception.Message -notlike 'Wrong language set *'){throw}
    $failed=$true
  }
  if(-not $failed){throw 'External observer accepted extra language'}
  Invoke-Setup @('--install') 4
  $bad=$tip.OpenSubKey('0x00000409')
  if($null -eq $bad){throw 'Fixture language disappeared'}
  try{if($bad.SubKeyCount -ne 0 -or $bad.ValueCount -ne 0){throw 'Fixture language changed'}}finally{$bad.Dispose()}
  $tip.DeleteSubKey('0x00000409',$true)
}finally{$tip.Dispose();$machine.Dispose()}
Assert-Registration $true
Invoke-Setup @('--uninstall')
Assert-Removed
Write-Output "Hosted embedded setup $Config real $memberCount/$memberCount installed bytes, dual-view registration, idempotence, remove/reinstall, preserved journal and synthetic sentinels PASS; no service launch"
