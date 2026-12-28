param(
  [Parameter(Mandatory=$true)][string]$Setup,
  [Parameter(Mandatory=$true)][ValidateSet('Cancel','Install')][string]$Choice
)
$ErrorActionPreference = 'Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
   $env:RUNNER_OS -ne 'Windows' -or $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME'){
  throw 'Explicit disposable hosted UI test only'
}
$expected = [IO.Path]::GetFullPath((Join-Path $env:RUNNER_TEMP 'hagemi-060-bootstrap/Release/HagemiIME-HostedBootstrap.exe'))
$actual = [IO.Path]::GetFullPath($Setup)
if(-not [string]::Equals($actual,$expected,[StringComparison]::OrdinalIgnoreCase) -or
   -not (Test-Path -LiteralPath $expected -PathType Leaf) -or
   ((Get-Item -LiteralPath $expected).Attributes -band [IO.FileAttributes]::ReparsePoint)){
  throw 'Only exact built hosted bootstrap is allowed'
}
$Setup=$expected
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
  public static bool Dispatch(uint pid,int id) {
    IntPtr target=IntPtr.Zero, button=IntPtr.Zero;
    int matches=0;
    EnumWindows(delegate(IntPtr h,IntPtr ignored){
      uint actual=0;
      if(GetWindowThreadProcessId(h,out actual)==0||actual!=pid||!IsWindowVisible(h))return true;
      StringBuilder cls=new StringBuilder(64), title=new StringBuilder(128);
      GetClassName(h,cls,cls.Capacity);GetWindowText(h,title,title.Capacity);
      if(cls.ToString()!="#32770"||title.ToString()!="Hagemi IME")return true;
      IntPtr candidate=GetDlgItem(h,id);uint bpid=0;
      if(candidate==IntPtr.Zero||GetWindowThreadProcessId(candidate,out bpid)==0||bpid!=pid)return true;
      ++matches;target=h;button=candidate;return true;
    },IntPtr.Zero);
    if(matches!=1)return false;
    uint check=0,checkButton=0;
    if(GetWindowThreadProcessId(target,out check)==0||check!=pid||
       GetWindowThreadProcessId(button,out checkButton)==0||checkButton!=pid)return false;
    return PostMessage(target,0x0111,new IntPtr(id),button);
  }
}
'@
}
$start=[Diagnostics.ProcessStartInfo]::new()
$start.FileName=$Setup
$start.UseShellExecute=$false
$start.WorkingDirectory=Split-Path $Setup
foreach($key in @('GITHUB_ACTIONS','RUNNER_ENVIRONMENT','RUNNER_OS','GITHUB_REPOSITORY')){
  [void]$start.Environment.Remove($key)
}
$process=[Diagnostics.Process]::Start($start)
function Send-OwnedButton([int]$id,[int]$seconds) {
  $until=[DateTime]::UtcNow.AddSeconds($seconds)
  do{
    if($process.HasExited){throw "Owned dialog process exited before expected button: $($process.ExitCode)"}
    if([HagemiOwnedDialog]::Dispatch([uint32]$process.Id,$id)){return}
    Start-Sleep -Milliseconds 150
  }while([DateTime]::UtcNow -lt $until)
  throw "Owned dialog expected button $id not observed"
}
try{
  if($Choice -eq 'Cancel'){Send-OwnedButton 2 30}
  else{Send-OwnedButton 6 30; Send-OwnedButton 1 180}
  if(-not $process.WaitForExit(15000)){throw 'Owned dialog process did not terminate'}
  if($process.ExitCode -ne 0){throw "Owned dialog returned $($process.ExitCode)"}
  Write-Output "Actual owned bootstrap no-argument dialog $Choice command PASS (no UAC interaction)"
}finally{
  if(-not $process.HasExited){$process.Kill();$process.WaitForExit()}
  $process.Dispose()
}
