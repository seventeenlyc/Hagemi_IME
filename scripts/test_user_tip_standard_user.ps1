# Test-only Windows hosted experiment, not production installer or user-PC script.
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
    $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME') {
    throw 'Disposable hosted Windows fixture required'
}
$root=(Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if($root -cne (Resolve-Path $env:GITHUB_WORKSPACE).Path -or -not [Environment]::Is64BitProcess -or
   $PSVersionTable.PSVersion.Major -ne 5){throw 'Expected exact hosted workspace and x64 PS5.1'}
Import-Module International -ErrorAction Stop
Import-Module Microsoft.PowerShell.LocalAccounts -ErrorAction Stop
Import-Module ScheduledTasks -ErrorAction Stop
. (Join-Path $PSScriptRoot 'user_tip_standard_fixture.ps1')
$archive=Join-Path $env:RUNNER_TEMP 'hagemi-tip-artifact/HagemiIME-preview-3b7ac90c35f3-windows-x86-x64.zip'
$expectedSha='bfe50e5436e17dceefc66c3ac31be95297aee1a05a682052efe1bd4c2e7ebffc'
if((Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash.ToLowerInvariant() -cne $expectedSha){throw 'Pinned archive mismatch'}
$originalList=Get-WinUserLanguageList
$original=Get-FullSnapshot
if(ContainsProduct $original){throw 'Existing product refused'}
AssertProductAbsent
function Restore-OriginalListBeforeUnregister {
    if(-not (EqualSnapshot (Get-FullSnapshot) $original)){
        Set-WinUserLanguageList -LanguageList $originalList -Force
    }
    if(-not (EqualSnapshot (Get-FullSnapshot) $original)){throw 'Fixture original language list or default override not restored before unregister'}
    Show-ProductState 'after fixture list restore, before unregister'
}
function Assert-OriginalAfterUnregister {
    Show-ProductState 'after both unregister operations, before final language read'
    if(-not (EqualSnapshot (Get-FullSnapshot) $original)){throw 'Fixture original language list or default override drifted after unregister'}
    Show-ProductState 'after final language read'
    AssertProductAbsent
}

$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try {
    if(-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted parent is not admin'}
    $ownerSid=$identity.User
}finally{$identity.Dispose()}
$nonce=[guid]::NewGuid().ToString('N')
$name='hmg'+$nonce.Substring(0,12)
$taskName='HagemiTipStandard-'+$nonce
$work=Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) $taskName
if((Test-Path -LiteralPath $work) -or (Get-LocalUser -Name $name -ErrorAction SilentlyContinue) -or
   (Get-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction SilentlyContinue)){throw 'Fixture collision'}
$reg64=Join-Path $env:WINDIR 'System32/regsvr32.exe'
$reg32=Join-Path $env:WINDIR 'SysWOW64/regsvr32.exe'
$dll64=Join-Path $work 'payload/weaselx64.dll'
$dll32=Join-Path $work 'payload/weasel.dll'
$user=$null;$madeDir=$false;$madeTask=$false;$attempt64=$false;$attempt32=$false
$env:TEXTSERVICE_PROFILE='hans'
$env:HAGEMI_LOCAL_MOCK_PREVIEW='0'
function Set-FixtureAcl([string]$path,[Security.Principal.SecurityIdentifier]$fixtureSid,[bool]$output){
    $acl=New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true,$false)
    $acl.SetOwner($ownerSid)
    $inherit=[Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
    $prop=[Security.AccessControl.PropagationFlags]::None
    $allow=[Security.AccessControl.AccessControlType]::Allow
    foreach($principal in @($ownerSid,[Security.Principal.SecurityIdentifier]::new('S-1-5-18'))){
        $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($principal,[Security.AccessControl.FileSystemRights]::FullControl,$inherit,$prop,$allow))
    }
    $rights=if($output){[Security.AccessControl.FileSystemRights]::Modify}else{[Security.AccessControl.FileSystemRights]::ReadAndExecute}
    $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($fixtureSid,$rights,$inherit,$prop,$allow))
    Set-Acl -LiteralPath $path -AclObject $acl
}
try {
    # Fresh synthetic local account only; no user-supplied credentials and no password stored in the task.
    $pw=ConvertTo-SecureString ('aZ9!'+[guid]::NewGuid().ToString('N')) -AsPlainText -Force
    try{$user=New-LocalUser -Name $name -Password $pw -AccountNeverExpires -PasswordNeverExpires -UserMayNotChangePassword}
    finally{$pw.Dispose()}
    $sid=$user.SID
    $usersSid=[Security.Principal.SecurityIdentifier]::new('S-1-5-32-545')
    if(-not @(Get-LocalGroupMember -SID $usersSid | Where-Object {$_.SID.Value -ceq $sid.Value}).Count){
        Add-LocalGroupMember -SID $usersSid -Member $user
    }
    if(@(Get-LocalGroupMember -SID ([Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')) | Where-Object {$_.SID.Value -ceq $sid.Value}).Count){throw 'Unexpected administrative membership'}
    New-Item -ItemType Directory -Path $work | Out-Null
    $madeDir=$true
    Set-FixtureAcl $work $sid $false
    $out=Join-Path $work 'output'
    New-Item -ItemType Directory -Path $out | Out-Null
    Set-FixtureAcl $out $sid $true
    $sid.Value | Set-Content -LiteralPath (Join-Path $work 'fixture.sid') -Encoding Ascii
    foreach($file in @('test_user_tip_standard_child.ps1','user_tip_standard_fixture.ps1','ensure_user_tip.ps1')){
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination (Join-Path $work $file)
    }
    $payload=Join-Path $work 'payload'
    Expand-Archive -LiteralPath $archive -DestinationPath $payload
    $manifest=Get-Content -LiteralPath (Join-Path $payload 'BUILD_INFO.json') -Raw | ConvertFrom-Json
    if($manifest.commit -cne '3b7ac90c35f3ecc7b9de6d1f88fae5b425ec92bbb051a55f780b868b537f4087' -or
       $manifest.installation_performed -isnot [bool] -or $manifest.installation_performed){throw 'Preview manifest mismatch'}
    foreach($entry in $manifest.file_sha256.PSObject.Properties){
        if((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $payload $entry.Name)).Hash.ToLowerInvariant() -cne $entry.Value){throw 'Pinned member mismatch'}
    }
    Write-Host 'Pinned preview archive and all recorded members verified'
    $attempt64=$true;RunReg $reg64 $dll64 $false
    $attempt32=$true;RunReg $reg32 $dll32 $false
    Assert-RegisteredProduct Registry64 $dll64
    Assert-RegisteredProduct Registry32 $dll32
    $powershell=Join-Path $env:WINDIR 'System32/WindowsPowerShell/v1.0/powershell.exe'
    $argsLine='-NoLogo -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "'+(Join-Path $work 'test_user_tip_standard_child.ps1')+'" -ExpectedSid '+$sid.Value+' -Nonce '+$nonce
    $action=New-ScheduledTaskAction -Execute $powershell -Argument $argsLine -WorkingDirectory $work
    # S4U is intentionally non-interactive/no network access, no password stored.
    $principal=New-ScheduledTaskPrincipal -UserId ($env:COMPUTERNAME+'\'+$name) -LogonType S4U -RunLevel Limited
    $settings=New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Minutes 2)
    Register-ScheduledTask -TaskName $taskName -TaskPath '\' -Action $action -Principal $principal -Settings $settings | Out-Null
    $madeTask=$true
    $task=(Get-ScheduledTask -TaskName $taskName -TaskPath '\')
    $recordedUser=[string]$task.Principal.UserId
    $recordedSid=if($recordedUser -match '^S-1-'){[Security.Principal.SecurityIdentifier]::new($recordedUser)}
       else{([Security.Principal.NTAccount]::new($recordedUser)).Translate([Security.Principal.SecurityIdentifier])}
    if($recordedSid.Value -cne $sid.Value -or [string]$task.Principal.LogonType -cne 'S4U' -or
       [string]$task.Principal.RunLevel -cne 'Limited'){throw 'Task principal readback mismatch'}
    $initial=(Get-ScheduledTaskInfo -TaskName $taskName -TaskPath '\').LastRunTime
    Start-ScheduledTask -TaskName $taskName -TaskPath '\'
    $deadline=[DateTime]::UtcNow.AddSeconds(150)
    $finished=$false
    do {
        Start-Sleep -Seconds 2
        $state=(Get-ScheduledTask -TaskName $taskName -TaskPath '\').State
        $info=Get-ScheduledTaskInfo -TaskName $taskName -TaskPath '\'
        if($info.LastRunTime -ne $initial -and $state -notin @('Running','Queued')){$finished=$true;break}
    }while([DateTime]::UtcNow -lt $deadline)
    $log=Join-Path $out 'evidence.txt'
    $content=if(Test-Path -LiteralPath $log){Get-Content -LiteralPath $log -Raw}else{''}
    if($content){Write-Host $content}
    if(-not $finished -or $info.LastTaskResult -ne 0 -or $content -notmatch '(?m)^STANDARD_USER_TIP_PROBE_PASS\r?$'){
        throw "Standard S4U probe failed or timed out, task result=$($info.LastTaskResult)"
    }
    Write-Host 'Confirmed scheduled standard-user probe success (noninteractive only)'
} finally {
    $errors=@()
    $taskStopped=$true
    if($madeTask){
        $taskStopped=$false
        try{
            $state=(Get-ScheduledTask -TaskName $taskName -TaskPath '\').State
            if($state -in @('Running','Queued')){Stop-ScheduledTask -TaskName $taskName -TaskPath '\'}
            for($i=0;$i -lt 20;$i++){
                if((Get-ScheduledTask -TaskName $taskName -TaskPath '\').State -notin @('Running','Queued')){break}
                Start-Sleep -Milliseconds 250
            }
            if((Get-ScheduledTask -TaskName $taskName -TaskPath '\').State -in @('Running','Queued')){throw 'Fixture task still running'}
            $taskStopped=$true
            Unregister-ScheduledTask -TaskName $taskName -TaskPath '\' -Confirm:$false
            if(Get-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction SilentlyContinue){throw 'Fixture task still registered'}
        }catch{$errors+=($_.Exception.Message)}
    }
    if(-not $taskStopped){throw ('Fixture task not confirmed stopped; preserving isolated runner fixture: '+($errors -join '; '))}
    try{Restore-OriginalListBeforeUnregister}catch{$errors+=($_.Exception.Message)}
    if($attempt32){try{RunReg $reg32 $dll32 $true}catch{$errors+=($_.Exception.Message)}}
    if($attempt64){try{RunReg $reg64 $dll64 $true}catch{$errors+=($_.Exception.Message)}}
    try{Assert-OriginalAfterUnregister}catch{$errors+=($_.Exception.Message)}
    if($null -ne $user){
        try{
            $ownedSid=$user.SID.Value
            for($i=0;$i -lt 20;$i++){
                $profiles=@(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$ownedSid'")
                if(-not @($profiles | Where-Object {$_.Loaded}).Count){break}
                Start-Sleep -Milliseconds 500
            }
            foreach($profile in $profiles){
                if($profile.SID -cne $ownedSid -or $profile.Special -or $profile.Loaded){throw 'Owned fixture profile not safe to remove'}
                Remove-CimInstance -InputObject $profile
            }
            if(@(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$ownedSid'").Count){throw 'Fixture profile still exists'}
        }catch{$errors+=($_.Exception.Message)}
        try{
            Remove-LocalUser -SID $user.SID
            if(Get-LocalUser -SID $user.SID -ErrorAction SilentlyContinue){throw 'Fixture account still exists'}
        }catch{$errors+=($_.Exception.Message)}
    }
    if($madeDir){try{Remove-Item -LiteralPath $work -Recurse -Force}catch{$errors+=($_.Exception.Message)}}
    if($errors.Count){throw ('Hosted fixture cleanup failures: '+($errors -join '; '))}
    Write-Host 'Owned task/account/profile/root cleanup and original administrator list/registry restored PASS'
}
Write-Host 'Evidence covers noninteractive standard Medium IL only, not physical Win+Space or production first-run'
