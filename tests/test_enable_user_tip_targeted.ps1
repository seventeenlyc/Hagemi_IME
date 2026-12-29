Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../scripts/enable_user_tip_targeted.ps1')
function Check($Condition,[string]$Message){if(-not $Condition){throw $Message}}
function New-Snapshot {
    [pscustomobject]@{DefaultTip='0409:00000409';Languages=@(
      [pscustomobject]@{LanguageTag='en-US';EnglishName='English';InputMethodTips=@('0409:00000409');Handwriting=$false},
      [pscustomobject]@{LanguageTag='zh-CN';EnglishName='Chinese';InputMethodTips=@('0804:00000804');Handwriting=$true})}
}
function New-Adapter([string]$Mode) {
    $a=[pscustomobject]@{Mode=$Mode;State=(New-Snapshot);Reads=0;Checks=0;Calls=0}
    if($Mode -ceq 'present'){$a.State.Languages[1].InputMethodTips+=@(Get-HagemiProductTip)}
    if($Mode -ceq 'missing'){$a.State.Languages=@($a.State.Languages[0])}
    if($Mode -ceq 'ambiguous'){$a.State.Languages+=@([pscustomobject]@{LanguageTag='zh-Hans';InputMethodTips=@()})}
    $a|Add-Member ScriptMethod IsRegistrationVerified {
      $this.Checks++
      if($this.Mode -ceq 'registration' -or ($this.Mode -ceq 'registrationRace' -and $this.Checks -eq 2) -or ($this.Mode -ceq 'postRegistration' -and $this.Checks -eq 3)){return $false}
      return $true
    }
    $a|Add-Member ScriptMethod ReadSnapshot {
      $this.Reads++
      if($this.Mode -ceq 'preRace' -and $this.Reads -eq 2){$this.State.Languages[0].Handwriting=$true}
      if($this.Mode -ceq 'postReadFailure' -and $this.Reads -ge 3){throw 'Read failed'}
      if($this.Mode -ceq 'delayed' -and $this.Reads -eq 4){$this.State.Languages[1].InputMethodTips+=@(Get-HagemiProductTip)}
      return $this.State
    }
    $a|Add-Member ScriptMethod AppendFixedProductTip {
      $this.Calls++
      if($this.Mode -ceq 'throw') {throw 'Unconfirmed native action'}
      if($this.Mode -ceq 'false'){return $false}
      if($this.Mode -ceq 'nonbool'){return 'true'}
      if($this.Mode -cin @('delayed','timeout')){return $true}
      $this.State.Languages[1].InputMethodTips+=@(Get-HagemiProductTip)
      if($this.Mode -ceq 'defaultRace'){$this.State.DefaultTip='0804:00000804'}
      if($this.Mode -ceq 'metadataRace'){$this.State.Languages[0].Handwriting=$true}
      return $true
    }
    return $a
}
$cases=@(
 @('success','Appended',1),@('present','AlreadyPresent',0),@('missing','MissingSimplifiedChinese',0),
 @('ambiguous','AmbiguousSimplifiedChinese',0),@('registration','RegistrationNotVerified',0),
 @('registrationRace','RegistrationNotVerified',0),@('preRace','ConcurrencyConflict',0),
 @('throw','NativeOutcomeUnconfirmed',1),@('false','NativeOutcomeUnconfirmed',1),
 @('nonbool','NativeOutcomeUnconfirmed',1),@('defaultRace','ReadbackMismatch',1),
 @('metadataRace','ReadbackMismatch',1),@('postReadFailure','ReadbackFailed',1),
 @('delayed','Appended',1),@('timeout','ReadbackTimeout',1),@('postRegistration','RegistrationChanged',1)
)
foreach($c in $cases) {
 $a=New-Adapter $c[0];$r=Invoke-HagemiTargetedUserTip $a -ReadbackAttempts 3 -ReadbackIntervalMs 0
 Check ($r.Status -ceq $c[1]) ("Status for "+$c[0]+": "+$r.Status)
 Check ($a.Calls -eq $c[2]) ("Calls for "+$c[0])
 Check ($r.NativeAttempted -eq ($c[2] -eq 1)) 'Attempt marker mismatch'
 Check ($r.MayHaveChanged -eq ($c[2] -eq 1)) 'Uncertainty marker mismatch'
 Check ($r.Success -eq ($r.Status -cin @('Appended','AlreadyPresent'))) 'Success mismatch'
 if($c[0] -ceq 'success'){
   Check ($a.State.DefaultTip -ceq '0409:00000409') 'Default altered'
   Check (-not $a.State.Languages[0].Handwriting) 'Metadata altered'
   $again=Invoke-HagemiTargetedUserTip $a -ReadbackAttempts 1 -ReadbackIntervalMs 0
   Check ($again.Status -ceq 'AlreadyPresent' -and $a.Calls -eq 1) 'Idempotence'
 }
 Write-Host ("PASS "+$c[0])
}
Write-Host ("Target-only orchestration cases: "+$cases.Count)
exit 0
