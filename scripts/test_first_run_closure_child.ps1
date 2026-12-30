# Hosted disposable standard account only. This script never ships in the payload.
param([Parameter(Mandatory=$true)][ValidateSet('fresh','existing')][string]$Scenario,[switch]$CuratedHosted)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 PS5.1 required'}
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if($identity.Name -notmatch '\\hmg[0-9a-f]{12}$' -or $identity.IsSystem -or
       @($identity.Groups | Where-Object {$_.Value -ceq 'S-1-5-32-544'}).Count){throw 'Not owned disposable standard user'}
}finally{$identity.Dispose()}
if(([IO.Path]::GetFileName($PSScriptRoot)) -cnotmatch '^HagemiClosure-[0-9a-f]{32}$'){throw 'Unexpected fixture directory'}
$probe=Join-Path $PSScriptRoot 'HagemiIME-FirstRun-Closure-Probe.exe'
$active=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME\active'
$runtime=Join-Path $active 'x64'
$launcher=Join-Path $runtime 'HagemiIME-FirstRun.exe'
$deployer=Join-Path $runtime 'WeaselDeployer.exe'
$profile=Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'HagemiIME\Rime'
$local=Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'HagemiIME'
$state=Join-Path $local 'first_run_state.json'
$manifest=Get-FileHash -LiteralPath (Join-Path $active 'generation.manifest') -Algorithm SHA256
$expectedDigest=$manifest.Hash.ToLowerInvariant()
$stage=31
function Run-Owned([string]$app,[string]$argument,[int]$timeout){
    $params=@{FilePath=$app;WorkingDirectory=$runtime;PassThru=$true}
    if($argument){$params.ArgumentList=$argument}
    $p=Start-Process @params
    try{
        if(-not $p.WaitForExit($timeout)){$p.Kill();$p.WaitForExit();throw "Exact child timeout: $app"}
        if($p.ExitCode -ne 0){throw "Exact child $app exit $($p.ExitCode)"}
    }finally{$p.Dispose()}
}
function Read-ReadyPid {
    for($i=0;$i -lt 12;$i++){
        $result=@(& $probe --ready)
        if($LASTEXITCODE -eq 0 -and $result.Count -eq 1 -and "$($result[0])" -cmatch '^[1-9][0-9]{0,9}$'){return [uint32]$result[0]}
        Start-Sleep -Milliseconds 100
    }
    throw "Actual service readiness failed: $LASTEXITCODE"
}
function SnapshotJson {Get-TargetedTipSnapshotJson (Get-HagemiFullLanguageSnapshot)}
function Assert-CuratedCompiled {
    if(-not $CuratedHosted){return}
    $schema=Join-Path $profile 'build/luna_pinyin.schema.yaml'
    $table=Join-Path $profile 'build/hagemi_modern_curated.table.bin'
    foreach($p in @($schema,$table)){
        $item=Get-Item -LiteralPath $p -Force
        if($item.PSIsContainer -or $item.Length -le 0 -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Missing or invalid compiled curated data'}
    }
    if([IO.File]::ReadAllText($schema) -cnotmatch '(?m)^\s*-\s+hagemi_modern_curated\s*$'){throw 'Deployed schema does not opt into curated pack'}
}
function Assert-State {
    $s=Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
    if($s.schema_version -ne 1 -or $s.status -cne 'ready_at_check' -or $s.manifest_sha256 -cne $expectedDigest){throw 'Actual first-run state mismatch'}
}
try{
    & $probe --present
    if($LASTEXITCODE -ne 0){throw "Protected generation not recognized: $LASTEXITCODE"}
    if((Test-Path -LiteralPath $profile) -or (Test-Path -LiteralPath $state)){throw 'Disposable profile is not fresh'}
    $stage=32
    . (Join-Path $runtime 'first_run/enable_user_tip_targeted.ps1')
    . (Join-Path $runtime 'first_run/user_tip_targeted_windows.ps1')
    Initialize-HagemiTargetedTipApi
    $fixed=Get-HagemiProductTip
    # Only the temporary fixture initializes the language list; the installed
    # first-run launcher must only append its fixed product TIP.
    $fixture=New-WinUserLanguageList -Language 'en-US'
    $fixture.Add('zh-CN')
    foreach($e in $fixture){
        for($i=$e.InputMethodTips.Count-1;$i -ge 0;$i--){if([string]::Equals($e.InputMethodTips[$i],$fixed,[StringComparison]::OrdinalIgnoreCase)){$e.InputMethodTips.RemoveAt($i)}}
    }
    Set-WinUserLanguageList -LanguageList $fixture -Force
    $before=Get-HagemiFullLanguageSnapshot
    $plan=New-UserTipPlan -Snapshot $before -RegistrationVerified $true
    if($plan.Status -cne 'AppendPlanned' -or $before.Languages.Count -lt 2 -or @($before.Languages[$plan.TargetIndex].InputMethodTips).Count -lt 1){throw 'Baseline Chinese IME missing'}
    $expected=ConvertFrom-Json -InputObject (Get-TargetedTipSnapshotJson $before)
    $expected.Languages[$plan.TargetIndex].InputMethodTips=@($expected.Languages[$plan.TargetIndex].InputMethodTips)+@($fixed)
    $expectedJson=Get-TargetedTipSnapshotJson $expected
    $stage=33
    $default="patch:`n  ascii_composer/switch_key/Shift_L: commit_code`n  ascii_composer/switch_key/Shift_R: commit_code`n"
    $simplified="patch:`n  switches/@2/reset: 1`n"
    $defaultPath=Join-Path $profile 'default.custom.yaml'
    $simplifiedPath=Join-Path $profile 'luna_pinyin.custom.yaml'
    $utf8=[Text.UTF8Encoding]::new($false)
    if($Scenario -ceq 'existing'){
        New-Item -ItemType Directory -Path $profile -Force | Out-Null
        # Valid choices intentionally differ from the product's two defaults.
        $default="patch:`n  ascii_composer/switch_key/Shift_L: inline_ascii`n  ascii_composer/switch_key/Shift_R: commit_text`n"
        $simplified="patch:`n  switches/@2/reset: 0`n"
        [IO.File]::WriteAllText($defaultPath,$default,$utf8)
        [IO.File]::WriteAllText($simplifiedPath,$simplified,$utf8)
        [IO.File]::WriteAllText((Join-Path $profile 'existing-profile-sentinel.txt'),'fixed fixture sentinel',$utf8)
    }
    function Assert-PreservedProfile {
        if([Convert]::ToBase64String([IO.File]::ReadAllBytes($defaultPath)) -cne [Convert]::ToBase64String($utf8.GetBytes($default)) -or
           [Convert]::ToBase64String([IO.File]::ReadAllBytes($simplifiedPath)) -cne [Convert]::ToBase64String($utf8.GetBytes($simplified))){throw 'Seed/config preservation mismatch'}
        if($Scenario -ceq 'existing' -and
           [Convert]::ToBase64String([IO.File]::ReadAllBytes((Join-Path $profile 'existing-profile-sentinel.txt'))) -cne [Convert]::ToBase64String($utf8.GetBytes('fixed fixture sentinel'))){throw 'Existing sentinel changed'}
    }
    $stage=34
    try{Run-Owned $launcher '' 160000}catch{
        $initialFailure=$_.Exception.Message
        $diagnostic='';$direct='not attempted'
        try{
            $diagnostic=(@(& $probe --diagnose) -join ' ')
            $safeDiagnostic=$LASTEXITCODE -eq 0
            if($safeDiagnostic){
                # A separate, owned diagnostic only. A successful retry
                # cannot turn the failed launcher into a passing test.
                try{Run-Owned $deployer '/deploy' 65000;$direct='exit=0'}catch{$direct=$_.Exception.Message}
                $diagnostic+='; after direct deploy: '+(@(& $probe --diagnose) -join ' ')
            }
        }catch{$diagnostic+='; diagnostic failure: '+$_.Exception.Message}
        throw ("{0}; post-failure diagnostic: {1}; direct deploy: {2}" -f $initialFailure,$diagnostic,$direct)
    }
    Assert-State
    if((SnapshotJson) -cne $expectedJson){throw 'Actual first-run changed unrelated language/default metadata'}
    Assert-PreservedProfile
    Assert-CuratedCompiled
    $firstPid=Read-ReadyPid
    $stage=35
    Run-Owned $launcher '' 100000
    Assert-State
    if((Read-ReadyPid) -ne $firstPid -or (SnapshotJson) -cne $expectedJson){throw 'First-run retry failed idempotent TIP and resident service reuse'}
    Assert-PreservedProfile
    Assert-CuratedCompiled
    $stage=36
    # Force a genuine deployment rather than accepting exit code alone.
    # Only the disposable user's UI config is intentionally edited; the
    # original two fixture configs and sentinel must remain byte-for-byte.
    $uiCustom=Join-Path $profile 'weasel.custom.yaml'
    $uiBuild=Join-Path $profile 'build/weasel.yaml'
    $beforeBuild=(Get-FileHash -LiteralPath $uiBuild -Algorithm SHA256).Hash
    $beforeText=[IO.File]::ReadAllText($uiBuild)
    $expectedFont='(?m)^  font_point: 37\s*$'
    if($beforeText -cmatch $expectedFont){throw 'Unexpected initial fixture font value'}
    $uiPatch="patch:`n  style/font_point: 37`n"
    [IO.File]::WriteAllText($uiCustom,$uiPatch,$utf8)
    # Negative control: editing an input must not by itself replace the
    # deployed output. A no-op deployer would fail the postcondition.
    if((Get-FileHash -LiteralPath $uiBuild -Algorithm SHA256).Hash -cne $beforeBuild -or
       [IO.File]::ReadAllText($uiBuild) -cmatch $expectedFont -or (Read-ReadyPid) -ne $firstPid){throw 'Negative control or pre-deploy service mismatch'}
    Run-Owned $deployer '/deploy' 65000
    if((Get-FileHash -LiteralPath $uiBuild -Algorithm SHA256).Hash -ceq $beforeBuild -or
       [IO.File]::ReadAllText($uiBuild) -cnotmatch $expectedFont -or
       [Convert]::ToBase64String([IO.File]::ReadAllBytes($uiCustom)) -cne [Convert]::ToBase64String($utf8.GetBytes($uiPatch))){throw 'Actual deploy did not rebuild the changed configuration'}
    $resumed=$false
    for($i=0;$i -lt 40;$i++){
        try{if((Read-ReadyPid) -eq $firstPid){$resumed=$true;break}}catch{}
        Start-Sleep -Milliseconds 250
    }
    if(-not $resumed -or (SnapshotJson) -cne $expectedJson){throw 'Actual maintenance did not restore the same ready service and TIP'}
    Assert-PreservedProfile
    Assert-CuratedCompiled
    # Outer parent job cleanup terminates only this owned test tree and
    # confirms its descendants exited before uninstalling.
    exit 0
}catch{
    try{[IO.File]::WriteAllText((Join-Path $PSScriptRoot 'failure.txt'),"stage=$stage; $($_.Exception.Message)",[Text.UTF8Encoding]::new($false))}catch{}
    exit $stage
}
