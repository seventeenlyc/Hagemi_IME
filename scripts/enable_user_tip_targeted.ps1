# Target-only orchestration contract for Windows InstallLayoutOrTip.
# Unlike Invoke-EnsureUserTip, this does NOT offer an atomic whole-list CAS.
# The adapter only appends the fixed product TIP; it must never replace the
# language list, change default, remove entries, or accept a caller TIP.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'ensure_user_tip.ps1')

function Get-TargetedTipSnapshotJson($Snapshot) {
    if (-not (Test-ValidSnapshot $Snapshot)) { throw 'Invalid language snapshot' }
    return (ConvertTo-Json -InputObject $Snapshot -Depth 20 -Compress -WarningAction Stop)
}

function New-TargetedTipResult([string]$Status,[bool]$Attempted=$false) {
    return [pscustomobject]@{
        Status=$Status
        Success=($Status -cin @('Appended','AlreadyPresent'))
        NativeAttempted=$Attempted
        # Even on failure an attempted native call may have changed state.
        MayHaveChanged=$Attempted
    }
}

function Invoke-HagemiTargetedUserTip {
    param([Parameter(Mandatory=$true)]$Adapter,
          [ValidateRange(1,20)][int]$ReadbackAttempts=20,
          [ValidateRange(0,250)][int]$ReadbackIntervalMs=250)
    # ReadSnapshot returns the full ordered language metadata and override,
    # not only the projection consumed by New-UserTipPlan.
    # IsRegistrationVerified checks both architecture views and the pinned
    # product identity in the same ordinary-user context.
    # AppendFixedProductTip has no caller-controlled TIP/path/flags and only
    # invokes the documented one-target API with flags=0. Never use a
    # whole-list write or delete/undo any other user's concurrent changes.
    try {
        $verified=$Adapter.IsRegistrationVerified()
        if ($verified -isnot [bool] -or -not $verified) { return (New-TargetedTipResult 'RegistrationNotVerified') }
    } catch { return (New-TargetedTipResult 'RegistrationCheckFailed') }

    try {
        $baseline=$Adapter.ReadSnapshot()
        $baselineJson=Get-TargetedTipSnapshotJson $baseline
        # Deep detach from potentially shared/mutable adapter objects.
        $copy=ConvertFrom-Json -InputObject $baselineJson
        $plan=New-UserTipPlan -Snapshot $copy -RegistrationVerified $true
        if ($plan.Status -cnotin @('AppendPlanned','AlreadyPresent')) { return (New-TargetedTipResult $plan.Status) }
        $expected=ConvertFrom-Json -InputObject $baselineJson
        if ($plan.ShouldWrite) {
            $target=$expected.Languages[$plan.TargetIndex]
            $target.InputMethodTips=@($target.InputMethodTips)+@((Get-HagemiProductTip))
        }
        $expectedJson=Get-TargetedTipSnapshotJson $expected
    } catch { return (New-TargetedTipResult 'ReadOrSnapshotFailed') }
    try {
        # Recheck identity and read immediately before the native action.
        # This narrows but cannot eliminate the native API's race window.
        $verified=$Adapter.IsRegistrationVerified()
        if ($verified -isnot [bool] -or -not $verified) { return (New-TargetedTipResult 'RegistrationNotVerified') }
        $nowJson=Get-TargetedTipSnapshotJson ($Adapter.ReadSnapshot())
        if (-not [string]::Equals($baselineJson,$nowJson,[StringComparison]::Ordinal)) {
            return (New-TargetedTipResult 'ConcurrencyConflict')
        }
    } catch { return (New-TargetedTipResult 'PreflightFailed') }
    if (-not $plan.ShouldWrite) { return (New-TargetedTipResult 'AlreadyPresent') }

    try {
        $outcome=$Adapter.AppendFixedProductTip()
        if ($outcome -isnot [bool] -or -not $outcome) {
            return (New-TargetedTipResult 'NativeOutcomeUnconfirmed' $true)
        }
    } catch { return (New-TargetedTipResult 'NativeOutcomeUnconfirmed' $true) }
    for ($i=0;$i -lt $ReadbackAttempts;$i++) {
        try {
            $afterJson=Get-TargetedTipSnapshotJson ($Adapter.ReadSnapshot())
            if ([string]::Equals($afterJson,$expectedJson,[StringComparison]::Ordinal)) {
                $verified=$Adapter.IsRegistrationVerified()
                if ($verified -isnot [bool] -or -not $verified) {
                    return (New-TargetedTipResult 'RegistrationChanged' $true)
                }
                return (New-TargetedTipResult 'Appended' $true)
            }
            if (-not [string]::Equals($afterJson,$baselineJson,[StringComparison]::Ordinal)) {
                return (New-TargetedTipResult 'ReadbackMismatch' $true)
            }
        } catch { return (New-TargetedTipResult 'ReadbackFailed' $true) }
        if ($i+1 -lt $ReadbackAttempts -and $ReadbackIntervalMs -gt 0) {
            Start-Sleep -Milliseconds $ReadbackIntervalMs
        }
    }
    return (New-TargetedTipResult 'ReadbackTimeout' $true)
}
