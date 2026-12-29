# Test-only script located next to the parent-verified protected fixture exe.
# The caller holds the installed 89 generation and readiness marker throughout.
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if($identity.Name -notmatch '\\hmg[0-9a-f]{12}$' -or $identity.IsSystem -or
       @($identity.Groups | Where-Object {$_.Value -ceq 'S-1-5-32-544'}).Count){throw 'Not a disposable standard-account fixture'}
}finally{$identity.Dispose()}
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 PS5.1 required'}
if(([IO.Path]::GetFileName($PSScriptRoot)) -cnotmatch '^HagemiTipServer-[0-9a-f]{32}$'){throw 'Unexpected fixture root'}
$probe=Join-Path $PSScriptRoot 'HagemiIME-StandardRuntime-Probe.exe'
function Confirm-ExactRegistration {
    & $probe --registration-proof
    if($LASTEXITCODE -ne 0){throw 'Exact protected generation or registration check failed'}
    return $true
}
if(-not (Confirm-ExactRegistration)){throw 'Registration not verified'}
$active=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME\active\x64\first_run'
. (Join-Path $active 'enable_user_tip_targeted.ps1')
. (Join-Path $active 'user_tip_targeted_windows.ps1')
Initialize-HagemiTargetedTipApi
function SnapshotJson($snapshot){return (Get-TargetedTipSnapshotJson $snapshot)}
$fixed=Get-HagemiProductTip
$originalList=Get-WinUserLanguageList
$original=SnapshotJson (Get-HagemiFullLanguageSnapshot)
# Fixture only: simulate a user with en-US and Simplified Chinese installed.
# The shipped append implementation never writes the entire list or default.
try{
    $fixture=New-WinUserLanguageList -Language 'en-US'
    $fixture.Add('zh-CN')
    foreach($e in $fixture){
        for($i=$e.InputMethodTips.Count-1;$i -ge 0;$i--){if([string]::Equals($e.InputMethodTips[$i],$fixed,[StringComparison]::OrdinalIgnoreCase)){$e.InputMethodTips.RemoveAt($i)}}
    }
    Set-WinUserLanguageList -LanguageList $fixture -Force
    $before=Get-HagemiFullLanguageSnapshot
    $plan=New-UserTipPlan -Snapshot $before -RegistrationVerified (Confirm-ExactRegistration)
    if($plan.Status -cne 'AppendPlanned' -or $before.Languages.Count -lt 2 -or @($before.Languages[$plan.TargetIndex].InputMethodTips).Count -lt 1){throw 'Fixture baseline did not preserve ordinary Chinese IME'}
    $expected=ConvertFrom-Json -InputObject (SnapshotJson $before)
    $expected.Languages[$plan.TargetIndex].InputMethodTips=@($expected.Languages[$plan.TargetIndex].InputMethodTips)+@($fixed)
    $adapter=[pscustomobject]@{Calls=0}
    $adapter|Add-Member ScriptMethod IsRegistrationVerified {return (Confirm-ExactRegistration)}
    $adapter|Add-Member ScriptMethod ReadSnapshot {return (Get-HagemiFullLanguageSnapshot)}
    $adapter|Add-Member ScriptMethod AppendFixedProductTip {$this.Calls++;return [HagemiImeTargetedTip.Native]::AppendFixedProductTip()}
    $result=Invoke-HagemiTargetedUserTip -Adapter $adapter
    if($result.Status -cne 'Appended' -or -not $result.Success -or $adapter.Calls -ne 1 -or (SnapshotJson (Get-HagemiFullLanguageSnapshot)) -cne (SnapshotJson $expected)){throw 'Installed targeted TIP append failed'}
    $again=Invoke-HagemiTargetedUserTip -Adapter $adapter
    if($again.Status -cne 'AlreadyPresent' -or -not $again.Success -or $again.NativeAttempted -or $adapter.Calls -ne 1 -or (SnapshotJson (Get-HagemiFullLanguageSnapshot)) -cne (SnapshotJson $expected)){throw 'Installed targeted TIP idempotence failed'}
}finally{
    # Temporary owned test user only. Its profile will be removed by parent;
    # restoring the full list here is fixture cleanup, not product behavior.
    if((SnapshotJson (Get-HagemiFullLanguageSnapshot)) -cne $original){Set-WinUserLanguageList -LanguageList $originalList -Force}
    if((SnapshotJson (Get-HagemiFullLanguageSnapshot)) -cne $original){throw 'Fixture language state not restored'}
}
exit 0
