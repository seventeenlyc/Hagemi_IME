param(
    [Parameter(Mandatory=$true)]
    [ValidateSet('x86','x64')][string]$ExpectedArch
)
$ErrorActionPreference = 'Stop'
if (-not [Environment]::Is64BitOperatingSystem) { throw 'AMD64 Windows runner required' }
$actualArch = if ([Environment]::Is64BitProcess) { 'x64' } else { 'x86' }
if ($actualArch -ne $ExpectedArch) { throw 'Wrong verifier process architecture' }

# Only a fixed list of Windows system modules; never load any project binary.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.ComponentModel;
using System.Text;
public static class HagemiSystemImportProof {
    [StructLayout(LayoutKind.Sequential)]
    private struct FileInfo {
        public uint Attributes;
        public System.Runtime.InteropServices.ComTypes.FILETIME Created, Accessed, Written;
        public uint VolumeSerial, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
    }
    [DllImport("kernel32.dll", SetLastError=true)]
    private static extern bool GetFileInformationByHandle(SafeFileHandle file, out FileInfo info);
    public static string Identity(SafeFileHandle file) {
        FileInfo info;
        if (!GetFileInformationByHandle(file, out info)) throw new Win32Exception(Marshal.GetLastWin32Error());
        return String.Format("{0:X8}:{1:X8}{2:X8}", info.VolumeSerial, info.IndexHigh, info.IndexLow);
    }
    public static void RequireSameIdentity(SafeFileHandle a, SafeFileHandle b) {
        if (Identity(a) != Identity(b)) throw new InvalidOperationException("System file identity mismatch");
    }
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern uint GetWindowsDirectoryW(StringBuilder path, uint size);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern IntPtr LoadLibraryExW(string file, IntPtr reserved, uint flags);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern uint GetModuleFileNameW(IntPtr module, StringBuilder path, uint size);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern bool FreeLibrary(IntPtr module);
}
'@
$buffer = New-Object System.Text.StringBuilder 32768
$n = [HagemiSystemImportProof]::GetWindowsDirectoryW($buffer, [uint32]$buffer.Capacity)
if ($n -eq 0 -or $n -ge $buffer.Capacity) { throw 'Windows directory query failed' }
$system = Join-Path $buffer.ToString() $(if ($ActualArch -eq 'x64') { 'System32' } else { 'SysWOW64' })
$machine = if ($actualArch -eq 'x64') { 0x8664 } else { 0x014c }

# API-set contract is resolved by the OS loader, not assumed to be a physical file.
$names = [ordered]@{
    'api-ms-win-shcore-scaling-l1-1-1.dll' = 'shcore.dll'
    'd2d1.dll' = 'd2d1.dll'
    'd3d11.dll' = 'd3d11.dll'
    'dbghelp.dll' = 'dbghelp.dll'
    'dcomp.dll' = 'dcomp.dll'
    'dwrite.dll' = 'dwrite.dll'
    'dxgi.dll' = 'dxgi.dll'
    'msimg32.dll' = 'msimg32.dll'
    'wininet.dll' = 'wininet.dll'
}
# Controlled negative: two distinct existing system images must not compare equal.
$negativeA = [IO.File]::Open((Join-Path $system 'd2d1.dll'), [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
try {
    $negativeB = [IO.File]::Open((Join-Path $system 'd3d11.dll'), [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        $rejected = $false
        try { [HagemiSystemImportProof]::RequireSameIdentity($negativeA.SafeFileHandle, $negativeB.SafeFileHandle) }
        catch {
            if ($_.Exception.InnerException -is [InvalidOperationException] -and
                $_.Exception.InnerException.Message -eq 'System file identity mismatch') { $rejected = $true }
            else { throw }
        }
        if (-not $rejected) { throw 'Distinct system images were not rejected' }
    } finally { $negativeB.Dispose() }
} finally { $negativeA.Dispose() }
$results = @()
foreach ($name in $names.Keys) {
    $expected = Join-Path $system $names[$name]
    $item = Get-Item -LiteralPath $expected
    if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Not a plain system module: $expected"
    }
    # Keep a read handle denying write/delete before load and through signature.
    $guard = [IO.File]::Open($expected, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    $handle = [IntPtr]::Zero
    $loadedGuard = $null
    try {
        # LOAD_LIBRARY_SEARCH_SYSTEM32, no current directory or project path.
        $handle = [HagemiSystemImportProof]::LoadLibraryExW($name, [IntPtr]::Zero, 0x800)
        if ($handle -eq [IntPtr]::Zero) { throw "System-only loader rejected $name" }
        $path = New-Object System.Text.StringBuilder 32768
        $count = [HagemiSystemImportProof]::GetModuleFileNameW($handle, $path, [uint32]$path.Capacity)
        if ($count -eq 0 -or $count -ge $path.Capacity) { throw "Cannot resolve $name" }
        $resolved = $path.ToString()
        # The x86 loader may report the redirected System32 spelling. Validate
        # the actual SysWOW64 file and PE machine below; no other directory allowed.
        $redirected = Join-Path (Join-Path $buffer.ToString() 'System32') $names[$name]
        if (($resolved -ine $expected) -and
            -not ($actualArch -eq 'x86' -and $resolved -ieq $redirected)) {
            throw "Unexpected system module location for ${name}: $resolved"
        }
        $loadedGuard = [IO.File]::Open($resolved, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
        [HagemiSystemImportProof]::RequireSameIdentity($guard.SafeFileHandle, $loadedGuard.SafeFileHandle)
        if ($guard.Length -lt 64 -or $guard.Length -gt 128MB) { throw "Unexpected system image size: $name" }
        $raw = New-Object byte[] ([int]$guard.Length)
        $guard.Position = 0
        $read = 0
        while ($read -lt $raw.Length) {
            $n = $guard.Read($raw, $read, $raw.Length - $read)
            if ($n -eq 0) { throw "Short system image read: $name" }
            $read += $n
        }
        if ($raw.Length -lt 64 -or $raw[0] -ne 0x4d -or $raw[1] -ne 0x5a) { throw "Invalid DOS header: $name" }
        $off = [BitConverter]::ToUInt32($raw, 0x3c)
        if ($off -lt 64 -or $off -gt ($raw.Length - 6) -or
            [BitConverter]::ToUInt32($raw, [int]$off) -ne 0x4550 -or
            [BitConverter]::ToUInt16($raw, [int]$off + 4) -ne $machine) {
            throw "PE machine mismatch: $name"
        }
        $sig = Get-AuthenticodeSignature -LiteralPath $expected
        if ($sig.Status -ne 'Valid' -or $null -eq $sig.SignerCertificate -or
            $sig.SignerCertificate.Subject -notmatch '(?i)(?:^|,\s*)O=Microsoft Corporation(?:,|$)') {
            throw "Microsoft signature not verified: $name ($($sig.Status))"
        }
        $guard.Position = 0
        $digest = (Get-FileHash -Algorithm SHA256 -InputStream $guard).Hash.ToLowerInvariant()
        [HagemiSystemImportProof]::RequireSameIdentity($guard.SafeFileHandle, $loadedGuard.SafeFileHandle)
        $results += [ordered]@{
            import = $name
            loaded = $resolved
            verified_system_file = $expected
            machine = ('0x{0:X4}' -f $machine)
            sha256 = $digest
            volume_file_id = [HagemiSystemImportProof]::Identity($guard.SafeFileHandle)
            signer = $sig.SignerCertificate.Subject
        }
    } finally {
        if ($null -ne $loadedGuard) { $loadedGuard.Dispose() }
        $guard.Dispose()
        if ($handle -ne [IntPtr]::Zero -and -not [HagemiSystemImportProof]::FreeLibrary($handle)) { throw 'FreeLibrary failed' }
    }
}
if ($results.Count -ne 9) { throw 'System import count mismatch' }
[ordered]@{ architecture = $actualArch; windows_version = [Environment]::OSVersion.Version.ToString(); imports = $results } | ConvertTo-Json -Depth 5
Write-Output "System-only Windows import evidence ${actualArch}: 9/9"
