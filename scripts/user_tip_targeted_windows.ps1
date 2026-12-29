# Windows-only primitives. No action occurs when dot-sourced.
# A caller must establish ordinary user identity and trustworthy registration
# before using these through Invoke-HagemiTargetedUserTip.
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'

function Get-HagemiFullLanguageSnapshot {
    $override=Get-WinDefaultInputMethodOverride
    $defaultTip=if($null -eq $override){$null}else{[string]$override.InputMethodTip}
    $items=@(
      foreach($entry in (Get-WinUserLanguageList)){
        $fields=[ordered]@{}
        foreach($prop in $entry.PSObject.Properties){
          if($prop.Name -ceq 'InputMethodTips'){$fields[$prop.Name]=@($prop.Value)}
          else{$fields[$prop.Name]=$prop.Value}
        }
        [pscustomobject]$fields
      }
    )
    return [pscustomobject]@{DefaultTip=$defaultTip;Languages=$items}
}

function Initialize-HagemiTargetedTipApi {
    if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT -or
        -not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5) {
        throw 'Targeted TIP API requires Windows x64 PowerShell 5.1'
    }
    Import-Module International -ErrorAction Stop
    if ('HagemiImeTargetedTip.Native' -as [type]) {return}
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.ComponentModel;
namespace HagemiImeTargetedTip {
 public static class Native {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
  static extern IntPtr LoadLibraryExW(string file, IntPtr reserved, uint flags);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, ExactSpelling=true, SetLastError=true)]
  static extern IntPtr GetProcAddress(IntPtr module, string name);
  [DllImport("kernel32.dll", SetLastError=true)]
  static extern bool FreeLibrary(IntPtr module);
  [UnmanagedFunctionPointer(CallingConvention.Winapi, CharSet=CharSet.Unicode)]
  [return: MarshalAs(UnmanagedType.Bool)]
  delegate bool Install(string profile,uint flags);
  public static bool AppendFixedProductTip() {
   // No caller-controlled profile or flags, no whole-list operation.
   IntPtr module=LoadLibraryExW("input.dll",IntPtr.Zero,0x00000800);
   if(module==IntPtr.Zero)throw new Win32Exception(Marshal.GetLastWin32Error());
   try {
     IntPtr fn=GetProcAddress(module,"InstallLayoutOrTip");
     if(fn==IntPtr.Zero)throw new Win32Exception(Marshal.GetLastWin32Error());
     return ((Install)Marshal.GetDelegateForFunctionPointer(fn,typeof(Install)))(
        "0x0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}",0);
   } finally {FreeLibrary(module);}
  }
 }
}
'@
}
