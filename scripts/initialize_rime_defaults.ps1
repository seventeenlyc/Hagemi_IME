# Seed missing Rime configuration files only. Never replace an existing file.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][AllowEmptyString()][string]$UserDataRoot
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$guards = New-Object 'System.Collections.Generic.List[System.IDisposable]'

# Hold local directory handles without FILE_SHARE_DELETE, and reject
# reparse points and noncanonical aliases. This module is not an elevated
# installer and must never be used to initialize an unrelated profile.
function Assert-CanonicalLocalPath([string]$Path) {
    if ([string]::IsNullOrWhiteSpace($Path) -or $Path -cnotmatch '^[A-Za-z]:\\[^\\/]' -or
        $Path.IndexOf([char]0) -ge 0 -or $Path.Contains('/') -or $Path.Substring(2) -match '[:*?"<>|]') {
        throw 'Expected an absolute local Windows directory.'
    }
    $normalized = $Path.TrimEnd('\')
    foreach ($component in $normalized.Substring(3).Split('\')) {
        if ($component.Length -eq 0 -or $component -in @('.','..') -or
            $component.EndsWith('.') -or $component.EndsWith(' ') -or
            $component -match '^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$)') { throw 'Invalid path component.' }
    }
    $absolute = [IO.Path]::GetFullPath($normalized)
    if (-not [string]::Equals($absolute,$normalized,[StringComparison]::OrdinalIgnoreCase)) {
        throw 'Noncanonical directory path.'
    }
    return $absolute
}
function Initialize-DirectoryGuard {
    if ('HagemiDefaults.DirectoryGuard' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;
namespace HagemiDefaults {
 public static class DirectoryGuard {
  [StructLayout(LayoutKind.Sequential)]
  struct AttrTag { public uint FileAttributes; public uint ReparseTag; }
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
  static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security,
      uint disposition, uint flags, IntPtr template);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool GetFileInformationByHandleEx(SafeFileHandle handle, int infoClass,
      out AttrTag info, uint size);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
  static extern uint GetFinalPathNameByHandleW(SafeFileHandle handle, StringBuilder path,
      uint length, uint flags);
   [DllImport("advapi32.dll", SetLastError=true)]
  static extern bool GetTokenInformation(IntPtr token, int kind, IntPtr buffer, int size, out int required);
  [DllImport("advapi32.dll")]
  static extern IntPtr GetSidSubAuthorityCount(IntPtr sid);
  [DllImport("advapi32.dll")]
  static extern IntPtr GetSidSubAuthority(IntPtr sid, uint index);
  public static bool IsMediumIntegrity(IntPtr token) {
   int size;
   GetTokenInformation(token,25,IntPtr.Zero,0,out size);
   if(size<=IntPtr.Size || size>65536) return false;
   IntPtr buffer=Marshal.AllocHGlobal(size);
   try {
    int required;
    if(!GetTokenInformation(token,25,buffer,size,out required)) return false;
    IntPtr sid=Marshal.ReadIntPtr(buffer);
    if(sid==IntPtr.Zero) return false;
    byte count=Marshal.ReadByte(GetSidSubAuthorityCount(sid));
    if(count==0) return false;
    int level=Marshal.ReadInt32(GetSidSubAuthority(sid,(uint)(count-1)));
    return level>=0x2000 && level<0x3000;
   } finally {Marshal.FreeHGlobal(buffer);}
  }
  public static SafeFileHandle Hold(string path) {
   // OPEN_EXISTING, BACKUP_SEMANTICS | OPEN_REPARSE_POINT; no delete sharing.
   SafeFileHandle h=CreateFileW(path,0x80,3,IntPtr.Zero,3,0x02200000,IntPtr.Zero);
   if(h.IsInvalid){int e=Marshal.GetLastWin32Error();h.Dispose();throw new Win32Exception(e);}
   try {
    AttrTag attr;
    if(!GetFileInformationByHandleEx(h,9,out attr,8))throw new Win32Exception(Marshal.GetLastWin32Error());
    if((attr.FileAttributes&0x10)==0 || (attr.FileAttributes&0x400)!=0)
       throw new InvalidOperationException("Directory is missing or a reparse point.");
    StringBuilder s=new StringBuilder(32768);
    uint count=GetFinalPathNameByHandleW(h,s,(uint)s.Capacity,0);
    if(count==0 || count>=s.Capacity)throw new InvalidOperationException("Cannot verify final directory path.");
    string actual=s.ToString();
    if(!actual.StartsWith(@"\\?\",StringComparison.Ordinal) ||
       !String.Equals(actual.Substring(4).TrimEnd('\\'),path.TrimEnd('\\'),StringComparison.OrdinalIgnoreCase))
       throw new InvalidOperationException("Directory alias or final path mismatch.");
    return h;
   } catch { h.Dispose(); throw; }
  }
 }
}
'@
}
function Hold-Path([string]$Path) {
    $ancestors = New-Object 'System.Collections.Generic.List[string]'
    $cursor=$Path
    while ($cursor) {
        $ancestors.Add($cursor)
        $next=[IO.Path]::GetDirectoryName($cursor)
        if (-not $next -or $next -eq $cursor) { break }
        $cursor=$next
    }
    for ($i=$ancestors.Count-1; $i -ge 0; $i--) {
        $guards.Add([HagemiDefaults.DirectoryGuard]::Hold($ancestors[$i]))
    }
}
function Existing-File([string]$Path) {
    try { $item = Get-Item -LiteralPath $Path -Force -ErrorAction Stop }
    catch [System.Management.Automation.ItemNotFoundException] { return $null }
    if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Configuration target is not a plain file.'
    }
    return $item
}
function Write-MissingDefault([string]$Directory,[string]$Name,[byte[]]$Bytes) {
    $target=Join-Path $Directory $Name
    $item=Existing-File $target
    if ($null -ne $item) {
        # A zero-byte file might be deliberately empty. Do not infer ownership
        # from its size, and never replace it.
        $action=if($item.Length -eq 0){'preserved_empty'}else{'preserved'}
        return [pscustomobject]@{ file=$Name; action=$action; bytes=[long]$item.Length }
    }
    $tmp=Join-Path $Directory ('.'+$Name+'.'+[guid]::NewGuid().ToString('N')+'.tmp')
    $owned=$false
    try {
        $handle=[IO.File]::Open($tmp,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
        $owned=$true
        try {$handle.Write($Bytes,0,$Bytes.Length);$handle.Flush($true)}
        finally {$handle.Dispose()}
        # File.Move(source,destination) never replaces an existing destination.
        # A writer that wins the race keeps its file, even if it is empty.
        try {
            [IO.File]::Move($tmp,$target)
            $owned=$false
        } catch [IO.IOException] {
            $winner=Existing-File $target
            if ($null -eq $winner){throw}
            $action=if($winner.Length -eq 0){'preserved_empty'}else{'preserved'}
            return [pscustomobject]@{file=$Name;action=$action;bytes=[long]$winner.Length}
        }
        return [pscustomobject]@{file=$Name;action='created';bytes=[long]$Bytes.Length}
    } finally {
        if ($owned) { [IO.File]::Delete($tmp) }
    }
}
try {
    if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT){throw 'Windows required.'}
    $root=Assert-CanonicalLocalPath $UserDataRoot
    $roaming=[Environment]::GetFolderPath([Environment+SpecialFolder]::ApplicationData)
    $product=Join-Path $roaming 'HagemiIME\Rime'
    $temp=[IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
    $productPath=[string]::Equals($root,$product,[StringComparison]::OrdinalIgnoreCase)
    $testPath=$root.StartsWith($temp+'\hagemi_064_test_',[StringComparison]::OrdinalIgnoreCase)
    if (-not ($productPath -or $testPath)) {throw 'Root must be the product Rime directory or a dedicated temporary test directory.'}
    Initialize-DirectoryGuard
    if ($productPath) {
        $identity=[Security.Principal.WindowsIdentity]::GetCurrent()
        try {
            if (([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -or $identity.IsSystem -or -not [HagemiDefaults.DirectoryGuard]::IsMediumIntegrity($identity.Token)) {
                throw 'Refusing elevated or SYSTEM product initialization.'
            }
        } finally {$identity.Dispose()}
    }
    Hold-Path $root
    $utf8=[Text.UTF8Encoding]::new($false)
    $a="patch:`n  ascii_composer/switch_key/Shift_L: commit_code`n  ascii_composer/switch_key/Shift_R: commit_code`n"
    $b="patch:`n  switches/@2/reset: 1`n"
    $files=@(
        (Write-MissingDefault $root 'default.custom.yaml' ($utf8.GetBytes($a))),
        (Write-MissingDefault $root 'luna_pinyin.custom.yaml' ($utf8.GetBytes($b)))
    )
    Write-Output ([pscustomobject]@{status='ok';encoding='utf-8-no-bom';files=$files} | ConvertTo-Json -Depth 4 -Compress)
    exit 0
} catch {
    Write-Error ('initialize_rime_defaults failed: '+$_.Exception.Message) -ErrorAction Continue
    exit 1
} finally {
    for($i=$guards.Count-1;$i -ge 0;$i--){$guards[$i].Dispose()}
}
