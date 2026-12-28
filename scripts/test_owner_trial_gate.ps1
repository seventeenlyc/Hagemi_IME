$ErrorActionPreference='Stop'
. ./scripts/owner_trial_gate.ps1
$owner=@('seventeenlyc/Hagemi_IME','refs/heads/main','workflow_dispatch','seventeenlyc','233707199','seventeenlyc','true')
if(-not (Test-OwnerTrialDispatch @owner)){throw 'Owner positive gate failed'}
foreach($index in 0..6){
  $bad=$owner.Clone()
  $bad[$index]='not-authorized'
  if(Test-OwnerTrialDispatch @bad){throw "Incorrect owner dispatch gate component accepted: $index"}
}
$nonOwnerReplay=$owner.Clone();$nonOwnerReplay[5]='collaborator'
if(Test-OwnerTrialDispatch @nonOwnerReplay){throw 'Non-owner retry accepted'}
$nonOwnerInitial=$owner.Clone();$nonOwnerInitial[3]='collaborator';$nonOwnerInitial[4]='123'
if(Test-OwnerTrialDispatch @nonOwnerInitial){throw 'Non-owner initial dispatch accepted'}
$dir=Join-Path $env:RUNNER_TEMP ("owner-trial-gate-fixture-"+[Guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $dir -ErrorAction Stop)
$a=Join-Path $dir 'a.bin';$b=Join-Path $dir 'b.bin'
try{
  [IO.File]::WriteAllText($a,'prior-tested-bytes')
  [IO.File]::WriteAllText($b,'prior-tested-bytes')
  $before=(Get-FileHash -LiteralPath $a -Algorithm SHA256).Hash.ToLowerInvariant()
  Assert-OwnerTrialBinaryBinding $a $b $before
  [IO.File]::WriteAllText($a,'synchronized-changed-bytes')
  [IO.File]::WriteAllText($b,'synchronized-changed-bytes')
  $rejected=$false
  try{Assert-OwnerTrialBinaryBinding $a $b $before}catch{$rejected=$true}
  if(-not $rejected){throw 'Synchronized copy changes were incorrectly accepted'}
  Write-Output 'Owner dispatch/retry gate and same-digest binding negative tests PASS'
}finally{
  Remove-Item -LiteralPath $a,$b -ErrorAction SilentlyContinue
  Remove-Item -LiteralPath $dir -ErrorAction SilentlyContinue
}
