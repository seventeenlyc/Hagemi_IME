# Ordinary-user production wrapper. No arguments, arbitrary TIP, list writes,
# or default changes. The outer native launcher holds the protected generation.
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if($args.Count -ne 0 -or [Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT -or
  -not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){exit 2}
$expected=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME\active\x64\first_run'
if(-not [string]::Equals($PSScriptRoot,$expected,[StringComparison]::OrdinalIgnoreCase)){exit 3}
$launcher=Join-Path (Split-Path -Parent $PSScriptRoot) 'HagemiIME-FirstRun.exe'
function Confirm-ExactRegistration {
    & $launcher --registration-proof
    return ($LASTEXITCODE -eq 0)
}
try {
    if(-not (Confirm-ExactRegistration)){exit 4}
    . (Join-Path $PSScriptRoot 'enable_user_tip_targeted.ps1')
    . (Join-Path $PSScriptRoot 'user_tip_targeted_windows.ps1')
    Initialize-HagemiTargetedTipApi
    $adapter=[pscustomobject]@{}
    $adapter|Add-Member ScriptMethod IsRegistrationVerified {return (Confirm-ExactRegistration)}
    $adapter|Add-Member ScriptMethod ReadSnapshot {return (Get-HagemiFullLanguageSnapshot)}
    $adapter|Add-Member ScriptMethod AppendFixedProductTip {return [HagemiImeTargetedTip.Native]::AppendFixedProductTip()}
    $result=Invoke-HagemiTargetedUserTip -Adapter $adapter
    if($result.Success -and $result.Status -cin @('Appended','AlreadyPresent') -and (Confirm-ExactRegistration)){exit 0}
    exit 5
} catch {exit 6}
