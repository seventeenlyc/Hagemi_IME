param(
  [Parameter(Mandatory=$true)][string]$Setup,
  [Parameter(Mandatory=$true)][ValidateSet('Cancel','Install')][string]$Choice,
  [switch]$OwnerLauncherTrial,
  [switch]$CuratedOwnerTrial,
  [ValidatePattern('^[0-9a-f]{64}$')][string]$ExpectedManifest,
  [ValidatePattern('^[0-9a-f]{64}$')][string]$ExpectedSetupDigest
)
$ErrorActionPreference = 'Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
   $env:RUNNER_OS -ne 'Windows' -or $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME'){
  throw 'Explicit disposable hosted UI test only'
}
if($CuratedOwnerTrial -and $OwnerLauncherTrial){throw 'Explicit mutually exclusive owner GUI modes'}
if($CuratedOwnerTrial -and $env:GITHUB_REF_NAME -cne 'ai/HAGEMI-IME-103-CURATED-OWNER-TRIAL' -and $env:GITHUB_HEAD_REF -cne 'ai/HAGEMI-IME-103-CURATED-OWNER-TRIAL'){
    . (Join-Path $PSScriptRoot 'curated_owner_retention_gate.ps1')
    if(-not (Test-CuratedOwnerRetentionDispatch)){throw 'Dedicated curated owner branch or exact approved retention required'}
}
$ownerMode=$OwnerLauncherTrial -or $CuratedOwnerTrial
if($ownerMode){
  if(-not $ExpectedManifest -or -not $ExpectedSetupDigest){throw 'Owner launcher exact manifest and binary digest required'}
  $relative='hagemi-089-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
  if($CuratedOwnerTrial){$relative='hagemi-103-bootstrap/Release/HagemiIME-HostedBootstrap.exe'}
  $manifestDigest=$ExpectedManifest
}else{
  if($ExpectedManifest -or $ExpectedSetupDigest){throw 'Historical GUI profile does not accept custom digest'}
  $relative='hagemi-060-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
  $manifestDigest='22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257'
}
$expected = [IO.Path]::GetFullPath((Join-Path $env:RUNNER_TEMP $relative))
$actual = [IO.Path]::GetFullPath($Setup)
if(-not [string]::Equals($actual,$expected,[StringComparison]::OrdinalIgnoreCase) -or
   -not (Test-Path -LiteralPath $expected -PathType Leaf) -or
   ((Get-Item -LiteralPath $expected).Attributes -band [IO.FileAttributes]::ReparsePoint)){
  throw 'Only exact built hosted bootstrap is allowed'
}
$Setup=$expected
if($ownerMode -and (Get-FileHash -LiteralPath $Setup -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ExpectedSetupDigest){throw 'Owner bootstrap digest mismatch'}
# No UAC interaction: this supervisor is already elevated. It may only
# dispatch a standard button command to its own process's exact dialog.
if(-not ('HagemiOwnedDialog' -as [type])){
  Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class HagemiOwnedDialog {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h,StringBuilder t,int n);
  [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h,StringBuilder t,int n);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr h,int id);
  [DllImport("user32.dll",SetLastError=true)] static extern bool PostMessage(IntPtr h,uint msg,IntPtr wp,IntPtr lp);
  public static string Describe(uint pid) {
    StringBuilder result=new StringBuilder();
    EnumWindows(delegate(IntPtr h,IntPtr ignored){
      uint actual=0;
      if(GetWindowThreadProcessId(h,out actual)==0||actual!=pid)return true;
      StringBuilder cls=new StringBuilder(64), title=new StringBuilder(128);
      GetClassName(h,cls,cls.Capacity);GetWindowText(h,title,title.Capacity);
      result.Append(" class=").Append(cls).Append(" title=").Append(title)
        .Append(" visible=").Append(IsWindowVisible(h)).Append(" buttons=");
      foreach(int id in new int[]{1,2,6,7}) {
        IntPtr b=GetDlgItem(h,id);uint bpid=0;
        if(b!=IntPtr.Zero&&GetWindowThreadProcessId(b,out bpid)!=0&&bpid==pid)result.Append(id).Append(",");
      }
      return true;
    },IntPtr.Zero);
    return result.Length==0?"(no owned windows)":result.ToString();
  }
  public static bool Dispatch(uint pid,int id) {
    IntPtr target=IntPtr.Zero, button=IntPtr.Zero;
    int matches=0;
    EnumWindows(delegate(IntPtr h,IntPtr ignored){
      uint actual=0;
      if(GetWindowThreadProcessId(h,out actual)==0||actual!=pid||!IsWindowVisible(h))return true;
      StringBuilder cls=new StringBuilder(64), title=new StringBuilder(128);
      GetClassName(h,cls,cls.Capacity);GetWindowText(h,title,title.Capacity);
      if(cls.ToString()!="#32770"||title.ToString()!="Hagemi IME")return true;
      IntPtr candidate=IntPtr.Zero;
      if(id==0){
        // A final single acknowledgement can use IDOK or IDCANCEL on
        // different Windows messagebox implementations. Never accept the
        // initial Yes/No/Cancel dialog, or any multi-button prompt.
        foreach(int other in new int[]{3,4,5,6,7,10,11})
          if(GetDlgItem(h,other)!=IntPtr.Zero)return true;
        IntPtr ok=GetDlgItem(h,1), close=GetDlgItem(h,2);
        if((ok==IntPtr.Zero)==(close==IntPtr.Zero))return true;
        candidate=ok!=IntPtr.Zero?ok:close;
      }else candidate=GetDlgItem(h,id);
      uint bpid=0;
      if(candidate==IntPtr.Zero||GetWindowThreadProcessId(candidate,out bpid)==0||bpid!=pid||!IsWindowVisible(candidate))return true;
      ++matches;target=h;button=candidate;return true;
    },IntPtr.Zero);
    if(matches!=1)return false;
    uint check=0,checkButton=0;
    if(GetWindowThreadProcessId(target,out check)==0||check!=pid||
       GetWindowThreadProcessId(button,out checkButton)==0||checkButton!=pid)return false;
    StringBuilder buttonClass=new StringBuilder(64);
    GetClassName(button,buttonClass,buttonClass.Capacity);
    if(!String.Equals(buttonClass.ToString(),"Button",StringComparison.OrdinalIgnoreCase))return false;
    // Standard button click notification on the exact owned dialog control.
    // Post once; do not replay an install choice after dispatch.
    return PostMessage(button,0x00f5,IntPtr.Zero,IntPtr.Zero);
  }
}
'@
}
$start=[Diagnostics.ProcessStartInfo]::new()
$start.FileName=$Setup
$start.UseShellExecute=$false
$start.WorkingDirectory=Split-Path $Setup
foreach($key in @('GITHUB_ACTIONS','RUNNER_ENVIRONMENT','RUNNER_OS','GITHUB_REPOSITORY')){
  [void]$start.EnvironmentVariables.Remove($key)
}
$process=[Diagnostics.Process]::Start($start)
function Test-OwnedCommittedInstall {
  $root=Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)) 'HagemiIME'
  $journal=Join-Path $root 'journal.v1'
  try{
    $record=@(Get-Content -LiteralPath $journal -ErrorAction Stop)
    return ($record.Count -eq 8 -and $record[0] -ceq 'HAGEMI-INSTALL-JOURNAL-1' -and $record[4] -ceq '2' -and $record[1] -ceq 'i' -and $record[2] -ceq 'f' -and $record[3] -ceq 'c' -and
      $record[5] -cmatch '^[0-9a-f]{32}$' -and $record[6] -ceq '-' -and
      $record[7] -ceq $manifestDigest)
  }catch{return $false}
}
function Send-OwnedButton([int]$id,[int]$seconds) {
  $until=[DateTime]::UtcNow.AddSeconds($seconds)
  do{
    if($process.HasExited){throw "Owned dialog process exited before expected button: $($process.ExitCode)"}
    if(($id -ne 0 -or (Test-OwnedCommittedInstall)) -and
       [HagemiOwnedDialog]::Dispatch([uint32]$process.Id,$id)){
      Write-Output "Owned dialog standard button $id dispatched to PID $($process.Id)"
      return
    }
    Start-Sleep -Milliseconds 150
  }while([DateTime]::UtcNow -lt $until)
  Write-Output ("Owned dialog diagnostic:" + [HagemiOwnedDialog]::Describe([uint32]$process.Id))
  $root=Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)) 'HagemiIME'
  $journal=Join-Path $root 'journal.v1'
  Write-Output ("Owned product root present: "+(Test-Path -LiteralPath $root)+" journal present: "+(Test-Path -LiteralPath $journal))
  if(Test-Path -LiteralPath $journal -PathType Leaf){
    $diagnostic=Get-Content -LiteralPath $journal -ErrorAction SilentlyContinue
    if($diagnostic.Count -eq 8){Write-Output ("Owned journal operation/phase: "+$diagnostic[1]+"/"+$diagnostic[3])}
  }
  throw "Owned dialog expected button $id not observed"
}
try{
  if($Choice -eq 'Cancel'){Send-OwnedButton 2 30}
  else{
    Send-OwnedButton 6 30
    # Wait for exact committed fresh journal and one final owned button.
    # This is acknowledgement only; actual exit 0 remains mandatory.
    Send-OwnedButton 0 180
  }
  if(-not $process.WaitForExit(15000)){throw 'Owned dialog process did not terminate'}
  if($process.ExitCode -ne 0){throw "Owned dialog returned $($process.ExitCode)"}
  if($ownerMode -and (Get-FileHash -LiteralPath $Setup -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ExpectedSetupDigest){throw 'Owner bootstrap changed during GUI test'}
  Write-Output "Actual owned bootstrap no-argument dialog $Choice command PASS (no UAC interaction)"
}finally{
  if(-not $process.HasExited){$process.Kill();$process.WaitForExit()}
  $process.Dispose()
}
