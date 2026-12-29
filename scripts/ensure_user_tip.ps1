<#
Pure Hagemi user TIP planner and conditional-append orchestration.
No Windows language-list API is invoked here. A future real adapter must
provide atomic compare-and-append semantics or refuse; a read then an
unconditional whole-list write is NOT a valid adapter.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
function Get-HagemiProductTip { return '0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}' }
function Test-IsSimplifiedChineseLanguage($Entry) {
    return @('zh-CN','zh-Hans','zh-Hans-CN') -contains $Entry.LanguageTag
}
function Test-ValidSnapshot($Snapshot) {
    if ($null -eq $Snapshot -or $null -eq $Snapshot.PSObject.Properties['Languages'] -or
        $null -eq $Snapshot.PSObject.Properties['DefaultTip']) { return $false }
    if ($null -ne $Snapshot.DefaultTip -and $Snapshot.DefaultTip -isnot [string]) { return $false }
    if ($Snapshot.Languages -isnot [Collections.IList]) { return $false }
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($e in $Snapshot.Languages) {
        if ($null -eq $e -or $null -eq $e.PSObject.Properties['LanguageTag'] -or
            $null -eq $e.PSObject.Properties['InputMethodTips']) { return $false }
        if ($e.LanguageTag -isnot [string] -or $e.LanguageTag -notmatch '^[A-Za-z]{2,8}(?:-[A-Za-z0-9]{1,8})*$' -or
            -not $seen.Add($e.LanguageTag) -or $e.InputMethodTips -isnot [Collections.IList]) { return $false }
        foreach ($tip in $e.InputMethodTips) {
            if ($tip -isnot [string] -or [string]::IsNullOrWhiteSpace($tip)) { return $false }
        }
    }
    return $true
}
function Copy-Snapshot($Snapshot) {
    $langs = @(
        foreach ($e in $Snapshot.Languages) {
            [pscustomobject]@{LanguageTag=$e.LanguageTag; InputMethodTips=@($e.InputMethodTips)}
        }
    )
    return [pscustomobject]@{DefaultTip=$Snapshot.DefaultTip; Languages=$langs}
}
function ConvertTo-CanonicalSnapshot($Snapshot) {
    return ((Copy-Snapshot $Snapshot) | ConvertTo-Json -Depth 6 -Compress)
}
function New-PlanResult($Status,$TargetIndex=-1,$ProposedSnapshot=$null) {
    return [pscustomobject]@{Status=$Status; ShouldWrite=($Status -ceq 'AppendPlanned');
        TargetIndex=$TargetIndex; ProposedSnapshot=$ProposedSnapshot}
}
function New-UserTipPlan {
    param($Snapshot,$RegistrationVerified,[string]$ProductTip=(Get-HagemiProductTip))
    if ($RegistrationVerified -isnot [bool] -or -not $RegistrationVerified) {
        return (New-PlanResult 'RegistrationNotVerified')
    }
    if (-not [string]::Equals($ProductTip,(Get-HagemiProductTip),[StringComparison]::OrdinalIgnoreCase)) {
        return (New-PlanResult 'InvalidProductTip')
    }
    if (-not (Test-ValidSnapshot $Snapshot)) { return (New-PlanResult 'InvalidSnapshot') }
    $targets=@(); $occurrences=@()
    for ($i=0; $i -lt $Snapshot.Languages.Count; $i++) {
        $e=$Snapshot.Languages[$i]
        if (Test-IsSimplifiedChineseLanguage $e) { $targets += $i }
        foreach ($tip in $e.InputMethodTips) {
            if ([string]::Equals($tip,(Get-HagemiProductTip),[StringComparison]::OrdinalIgnoreCase)) { $occurrences += $i }
        }
    }
    if ($occurrences.Count -gt 1) { return (New-PlanResult 'ProductTipConflict') }
    if ($occurrences.Count -eq 1) {
        if ($targets -notcontains $occurrences[0]) { return (New-PlanResult 'ProductTipConflict') }
        return (New-PlanResult 'AlreadyPresent' $occurrences[0] (Copy-Snapshot $Snapshot))
    }
    if ($targets.Count -eq 0) { return (New-PlanResult 'MissingSimplifiedChinese') }
    if ($targets.Count -ne 1) { return (New-PlanResult 'AmbiguousSimplifiedChinese') }
    $index=$targets[0]
    $next=Copy-Snapshot $Snapshot
    $next.Languages[$index].InputMethodTips=@($next.Languages[$index].InputMethodTips)+@((Get-HagemiProductTip))
    return (New-PlanResult 'AppendPlanned' $index $next)
}
function New-EnsureResult($Status,$Attempted=$false,$Wrote=$false) {
    return [pscustomobject]@{
        Status=$Status
        Success=($Status -cin @('Appended','AlreadyPresent'))
        WriteAttempted=$Attempted
        WroteList=$Wrote
    }
}
function Invoke-EnsureUserTip {
    param([Parameter(Mandatory=$true)]$Adapter,[string]$ProductTip=(Get-HagemiProductTip))
    # Adapter must accept immutable baseline + expected append, check actual full
    # state and machine registration *at commit*, then return one of:
    # Applied, Conflict, RegistrationNotVerified, NotSupported. All non-Applied
    # statuses guarantee no mutation. Throw/unknown output is indeterminate.
    try { $verified=$Adapter.IsRegistrationVerified() }
    catch { return (New-EnsureResult 'RegistrationCheckFailed') }
    if ($verified -isnot [bool] -or -not $verified) { return (New-EnsureResult 'RegistrationNotVerified') }
    try { $snapshot=$Adapter.ReadSnapshot() }
    catch { return (New-EnsureResult 'ReadFailed') }
    if (-not (Test-ValidSnapshot $snapshot)) { return (New-EnsureResult 'InvalidSnapshot') }
    $baseline=Copy-Snapshot $snapshot
    $plan=New-UserTipPlan -Snapshot $baseline -RegistrationVerified $verified -ProductTip $ProductTip
    if (-not $plan.ShouldWrite) { return (New-EnsureResult $plan.Status) }
    # Do not fall back to read -> WriteSnapshot: it can silently lose changes.
    if ($null -eq $Adapter.PSObject.Methods['CompareAndAppend']) { return (New-EnsureResult 'NotSupported') }
    $expected=ConvertTo-CanonicalSnapshot $plan.ProposedSnapshot
    try {
        $outcome=$Adapter.CompareAndAppend((Copy-Snapshot $baseline),(Copy-Snapshot $plan.ProposedSnapshot))
    } catch { return (New-EnsureResult 'WriteOutcomeUnknown' $true $null) }
    if ($outcome -isnot [string]) { return (New-EnsureResult 'WriteOutcomeUnknown' $true $null) }
    switch -CaseSensitive ($outcome) {
        'Conflict' { return (New-EnsureResult 'ConcurrencyConflict' $true $false) }
        'RegistrationNotVerified' { return (New-EnsureResult 'RegistrationNotVerified' $true $false) }
        'NotSupported' { return (New-EnsureResult 'NotSupported' $true $false) }
        'Applied' { break }
        default { return (New-EnsureResult 'WriteOutcomeUnknown' $true $null) }
    }
    try { $after=$Adapter.ReadSnapshot() }
    catch { return (New-EnsureResult 'ReadBackFailed' $true $true) }
    if (-not (Test-ValidSnapshot $after) -or -not [string]::Equals((ConvertTo-CanonicalSnapshot $after),$expected,[StringComparison]::Ordinal)) {
        return (New-EnsureResult 'ReadBackMismatch' $true $true)
    }
    return (New-EnsureResult 'Appended' $true $true)
}
