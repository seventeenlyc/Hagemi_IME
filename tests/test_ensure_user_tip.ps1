<#
.SYNOPSIS
  Synthetic adapter unit tests for scripts/ensure_user_tip.ps1.

.DESCRIPTION
  Covers conditional append and fail-closed scenarios purely in-memory using synthetic language lists
  and injected adapters. Never touches real host language list, registry, or %APPDATA%.

.COMPATIBILITY
  Windows PowerShell 5.1 and PowerShell 7+.
#>
[CmdletBinding()]
param()

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent $scriptDir
. (Join-Path $repoRoot 'scripts\ensure_user_tip.ps1')

$msPinyin = '0804:{81D4E9C9-1D3B-41BC-9E6C-4B40BF79E35E}{FA550B04-5AD7-411F-A5AC-CA038EC515D7}'
$enUs = '0409:00000409'
$jaJp = '0411:{03B5835F-F03C-411B-9CE2-AA23E1171E36}{A76C93D9-5523-4E90-AAFA-4DB112F9AC76}'
$productTip = Get-HagemiProductTip

$passed = 0
$failed = 0

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw "ASSERTION FAILED: $Message"
    }
}

function New-MockAdapter {
    param(
        [Parameter(Mandatory = $true)]$InitialSnapshot,
        [bool]$RegistrationVerified = $true,
        [scriptblock]$OnBeforeSecondRead = $null,
        [scriptblock]$OnWrite = $null,
        [scriptblock]$OnReadBack = $null
    )

    $state = [pscustomobject]@{
        Snapshot             = (Copy-Snapshot -Snapshot $InitialSnapshot)
        RegistrationVerified = $RegistrationVerified
        ReadCount            = 0
        WriteCount           = 0
        OnBeforeSecondRead   = $OnBeforeSecondRead
        OnWrite              = $OnWrite
        OnReadBack           = $OnReadBack
    }

    $adapter = [pscustomobject]@{
        State = $state
    }
    $adapter | Add-Member -MemberType ScriptMethod -Name IsRegistrationVerified -Value {
        return $this.State.RegistrationVerified
    }
    $adapter | Add-Member -MemberType ScriptMethod -Name ReadSnapshot -Value {
        $this.State.ReadCount++
        if ($this.State.WriteCount -ge 1 -and $null -ne $this.State.OnReadBack) {
            return (& $this.State.OnReadBack $this.State)
        }
        return (Copy-Snapshot -Snapshot $this.State.Snapshot)
    }
    $adapter | Add-Member -MemberType ScriptMethod -Name CompareAndAppend -Value {
        param($baseline,$newSnapshot)
        if ($null -ne $this.State.OnBeforeSecondRead) { & $this.State.OnBeforeSecondRead $this.State }
        if ($this.State.RegistrationVerified -isnot [bool] -or -not $this.State.RegistrationVerified) { return 'RegistrationNotVerified' }
        if (-not [string]::Equals((ConvertTo-CanonicalSnapshot $this.State.Snapshot),(ConvertTo-CanonicalSnapshot $baseline),[StringComparison]::Ordinal)) {
            return 'Conflict'
        }
        $this.State.WriteCount++
        if ($null -ne $this.State.OnWrite) { return (& $this.State.OnWrite $this.State $newSnapshot) }
        $this.State.Snapshot = (Copy-Snapshot -Snapshot $newSnapshot)
        return 'Applied'
    }
    return $adapter
}

function Run-Test {
    param([string]$Name, [scriptblock]$Body)
    try {
        & $Body
        Write-Host "[PASS] $Name"
        $script:passed++
    }
    catch {
        Write-Host "[FAIL] $Name - $($_.Exception.Message)"
        $script:failed++
    }
}

Run-Test '1_normal_append_preserves_ms_pinyin_order_and_default' {
    $snap = [pscustomobject]@{
        DefaultTip = $msPinyin
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'zh-Hans-CN'; InputMethodTips = @($msPinyin) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True ($res.Success -and $res.Status -eq 'Appended' -and $res.WroteList) "Unexpected result: $($res | ConvertTo-Json -Compress)"
    Assert-True ($adapter.State.WriteCount -eq 1) 'Expected exactly 1 write'
    Assert-True ($adapter.State.Snapshot.DefaultTip -eq $msPinyin) 'Default TIP must remain Microsoft Pinyin'
    $tips = @($adapter.State.Snapshot.Languages[0].InputMethodTips)
    Assert-True ($tips.Count -eq 2 -and $tips[0] -eq $msPinyin -and $tips[1] -eq $productTip) 'TIP order mismatch'
}

Run-Test '2_multilingual_entries_preserved_untouched' {
    $snap = [pscustomobject]@{
        DefaultTip = $enUs
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'en-US'; InputMethodTips = @($enUs) },
            [pscustomobject]@{ LanguageTag = 'zh-CN'; InputMethodTips = @($msPinyin) },
            [pscustomobject]@{ LanguageTag = 'ja-JP'; InputMethodTips = @($jaJp) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True ($res.Success -and $res.Status -eq 'Appended') 'Expected Appended'
    Assert-True ($adapter.State.Snapshot.DefaultTip -eq $enUs) 'Default en-US must be preserved'
    Assert-True ($adapter.State.Snapshot.Languages[0].LanguageTag -eq 'en-US' -and $adapter.State.Snapshot.Languages[0].InputMethodTips[0] -eq $enUs) 'en-US mutated'
    Assert-True ($adapter.State.Snapshot.Languages[2].LanguageTag -eq 'ja-JP' -and $adapter.State.Snapshot.Languages[2].InputMethodTips[0] -eq $jaJp) 'ja-JP mutated'
    Assert-True (@($adapter.State.Snapshot.Languages[1].InputMethodTips).Count -eq 2) 'zh-CN should have 2 TIPs'
}

Run-Test '3_idempotent_already_present_no_write' {
    $snap = [pscustomobject]@{
        DefaultTip = $msPinyin
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'zh-CN'; InputMethodTips = @($msPinyin, $productTip) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True ($res.Success -and $res.Status -eq 'AlreadyPresent' -and -not $res.WroteList) 'Expected AlreadyPresent without write'
    Assert-True ($adapter.State.WriteCount -eq 0) 'CompareAndAppend must not write when already present'
}

Run-Test '4_missing_simplified_chinese_entry_rejected' {
    $snap = [pscustomobject]@{
        DefaultTip = $enUs
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'en-US'; InputMethodTips = @($enUs) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True (-not $res.Success -and $res.Status -eq 'MissingSimplifiedChinese' -and -not $res.WroteList) 'Expected MissingSimplifiedChinese'
    Assert-True ($adapter.State.WriteCount -eq 0) 'Must not write when zh-CN is missing'
}

Run-Test '5_unverified_registration_rejected' {
    $snap = [pscustomobject]@{
        DefaultTip = $msPinyin
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'zh-CN'; InputMethodTips = @($msPinyin) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap -RegistrationVerified $false
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True (-not $res.Success -and $res.Status -eq 'RegistrationNotVerified' -and -not $res.WroteList) 'Expected RegistrationNotVerified'
    Assert-True ($adapter.State.WriteCount -eq 0) 'Must not write when registration is unverified'
}

Run-Test '6_concurrent_modification_aborts_without_overwrite' {
    $snap = [pscustomobject]@{
        DefaultTip = $msPinyin
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'zh-CN'; InputMethodTips = @($msPinyin) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap -OnBeforeSecondRead {
        param($st)
        $st.Snapshot.DefaultTip = $enUs
    }
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True (-not $res.Success -and $res.Status -eq 'ConcurrencyConflict' -and -not $res.WroteList) 'Expected ConcurrencyConflict'
    Assert-True ($adapter.State.WriteCount -eq 0) 'Must not overwrite on concurrency conflict'
}

Run-Test '7_write_failure_reported_honestly' {
    $snap = [pscustomobject]@{
        DefaultTip = $msPinyin
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'zh-CN'; InputMethodTips = @($msPinyin) }
        )
    }
    $adapter = New-MockAdapter -InitialSnapshot $snap -OnWrite {
        param($st, $newSnap)
        throw 'simulated access denied'
    }
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True (-not $res.Success -and $res.Status -eq 'WriteOutcomeUnknown' -and $res.WriteAttempted -and $null -eq $res.WroteList) 'Expected indeterminate write outcome'
}

Run-Test '8_readback_mismatch_rejected' {
    $snap = [pscustomobject]@{
        DefaultTip = $msPinyin
        Languages  = @(
            [pscustomobject]@{ LanguageTag = 'zh-CN'; InputMethodTips = @($msPinyin) }
        )
    }
    # Simulate adapter changing default TIP unexpectedly during write.
    $adapter = New-MockAdapter -InitialSnapshot $snap -OnReadBack {
        param($st)
        $bad = Copy-Snapshot -Snapshot $st.Snapshot
        $bad.DefaultTip = $productTip
        return $bad
    }
    $res = Invoke-EnsureUserTip -Adapter $adapter
    Assert-True (-not $res.Success -and $res.Status -eq 'ReadBackMismatch') 'Expected ReadBackMismatch when default TIP changes'
}

Run-Test '9_non_chinese_tag_with_0804_tip_is_not_target' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='en-US'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'MissingSimplifiedChinese' -and $a.State.WriteCount -eq 0) 'Misclassified tag'
}
Run-Test '10_product_tip_in_wrong_language_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@(
        [pscustomobject]@{LanguageTag='en-US'; InputMethodTips=@($productTip)},
        [pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'ProductTipConflict' -and $a.State.WriteCount -eq 0) 'Duplicate across list'
}
Run-Test '11_multiple_targets_without_product_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@(
        [pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)},
        [pscustomobject]@{LanguageTag='zh-Hans-CN'; InputMethodTips=@()})}
    $r=New-UserTipPlan $snap $true
    Assert-True ($r.Status -ceq 'AmbiguousSimplifiedChinese') 'Ambiguous target accepted'
}
Run-Test '12_existing_duplicate_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($productTip,$productTip)})}
    $r=New-UserTipPlan $snap $true
    Assert-True ($r.Status -ceq 'ProductTipConflict') 'Duplicate accepted'
}
Run-Test '13_invalid_registration_and_wrong_identity_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    Assert-True ((New-UserTipPlan $snap 'false').Status -ceq 'RegistrationNotVerified') 'String registration accepted'
    Assert-True ((New-UserTipPlan $snap $true $msPinyin).Status -ceq 'InvalidProductTip') 'Foreign product accepted'
}
Run-Test '14_invalid_snapshot_non_string_and_scalar_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@(42)})}
    Assert-True ((New-UserTipPlan $snap $true).Status -ceq 'InvalidSnapshot') 'Integer TIP accepted'
    $snap.Languages[0].InputMethodTips=$msPinyin
    Assert-True ((New-UserTipPlan $snap $true).Status -ceq 'InvalidSnapshot') 'Scalar TIP list accepted'
    $snap.Languages[0].InputMethodTips=@($msPinyin)
    $snap.DefaultTip=42
    Assert-True ((New-UserTipPlan $snap $true).Status -ceq 'InvalidSnapshot') 'Integer default accepted'
}
Run-Test '15_null_default_is_preserved_and_empty_tips_supported' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-Hans-CN'; InputMethodTips=@()})}
    $a=New-MockAdapter $snap
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Success -and $null -eq $a.State.Snapshot.DefaultTip -and $a.State.Snapshot.Languages[0].InputMethodTips.Count -eq 1) 'Null/empty altered'
}
Run-Test '16_revoked_registration_at_commit_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap -OnBeforeSecondRead {param($st) $st.RegistrationVerified=$false}
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'RegistrationNotVerified' -and $a.State.WriteCount -eq 0) 'Revoked registration accepted'
}
Run-Test '17_missing_conditional_adapter_never_falls_back' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap
    $a.PSObject.Members.Remove('CompareAndAppend')
    $a | Add-Member ScriptMethod WriteSnapshot {throw 'unconditional write must never be called'}
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'NotSupported' -and -not $r.WriteAttempted) 'Fallback attempted'
}
Run-Test '18_throw_after_commit_is_indeterminate' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap -OnWrite {param($st,$next) $st.Snapshot=Copy-Snapshot $next; throw 'after commit'}
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'WriteOutcomeUnknown' -and $r.WriteAttempted -and $null -eq $r.WroteList) 'False no-write claim'
    Assert-True ($a.State.Snapshot.Languages[0].InputMethodTips.Count -eq 2) 'Fixture did not commit'
}
Run-Test '19_caller_variable_cannot_change_fixed_product_identity' {
    $saved=$script:productTip
    try {
        $script:productTip=$msPinyin
        $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@()})}
        $expected='0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
        Assert-True ([string]::Equals((Get-HagemiProductTip),$expected,[StringComparison]::Ordinal)) 'Identity polluted'
        $plan=New-UserTipPlan $snap $true
        Assert-True ([string]::Equals($plan.ProposedSnapshot.Languages[0].InputMethodTips[0],$expected,[StringComparison]::Ordinal)) 'Wrong TIP planned'
        Assert-True ((New-UserTipPlan $snap $true $msPinyin).Status -ceq 'InvalidProductTip') 'Wrong TIP accepted'
    } finally { $script:productTip=$saved }
}
Run-Test '20_ordinal_snapshot_compare_rejects_ignorable_unicode' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap -OnBeforeSecondRead {
        param($st)
        $st.Snapshot.Languages[0].InputMethodTips[0]=[string]$st.Snapshot.Languages[0].InputMethodTips[0]+[char]0x00AD
    }
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'ConcurrencyConflict' -and $a.State.WriteCount -eq 0) 'Ordinal change not seen'
    $b=New-MockAdapter $snap -OnReadBack {
        param($st)
        $s=Copy-Snapshot $st.Snapshot
        $s.Languages[0].InputMethodTips[0]=[string]$s.Languages[0].InputMethodTips[0]+[char]0x00AD
        return $s
    }
    Assert-True ((Invoke-EnsureUserTip $b).Status -ceq 'ReadBackMismatch') 'Ordinal read-back mismatch missed'
}
Run-Test '21_string_registration_at_commit_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@([pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($msPinyin)})}
    $a=New-MockAdapter $snap -OnBeforeSecondRead {param($st) $st.RegistrationVerified='false'}
    $r=Invoke-EnsureUserTip $a
    Assert-True ($r.Status -ceq 'RegistrationNotVerified' -and $a.State.WriteCount -eq 0) 'Truthy string accepted'
}
Run-Test '22_duplicate_across_language_entries_refused' {
    $snap=[pscustomobject]@{DefaultTip=$null; Languages=@(
        [pscustomobject]@{LanguageTag='zh-CN'; InputMethodTips=@($productTip)},
        [pscustomobject]@{LanguageTag='en-US'; InputMethodTips=@($productTip)})}
    Assert-True ((New-UserTipPlan $snap $true).Status -ceq 'ProductTipConflict') 'Global duplicate accepted'
}
Write-Host "SUMMARY: passed=$passed failed=$failed"
if ($failed -gt 0 -or $passed -ne 22) {
    exit 1
}
exit 0
