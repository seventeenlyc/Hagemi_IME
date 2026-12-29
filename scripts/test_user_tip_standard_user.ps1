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
$work=Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) ('HagemiTipStandard-'+$nonce)
if((Test-Path -LiteralPath $work) -or (Get-LocalUser -Name $name -ErrorAction SilentlyContinue)){throw 'Fixture collision'}
$reg64=Join-Path $env:WINDIR 'System32/regsvr32.exe'
$reg32=Join-Path $env:WINDIR 'SysWOW64/regsvr32.exe'
$dll64=Join-Path $work 'payload/weaselx64.dll'
$dll32=Join-Path $work 'payload/weasel.dll'
$user=$null;$pw=$null;$madeDir=$false;$attempt64=$false;$attempt32=$false;$childStarted=$false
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
    # Fresh synthetic local account only; no user-supplied or persisted password.
    $pw=ConvertTo-SecureString ('aZ9!'+[guid]::NewGuid().ToString('N')) -AsPlainText -Force
    $user=New-LocalUser -Name $name -Password $pw -AccountNeverExpires -PasswordNeverExpires -UserMayNotChangePassword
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
    foreach($file in @('test_user_tip_standard_child.ps1','user_tip_standard_fixture.ps1','ensure_user_tip.ps1','enable_user_tip_targeted.ps1','user_tip_targeted_windows.ps1')){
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
    $argsLine='"'+$powershell+'" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "'+(Join-Path $work 'test_user_tip_standard_child.ps1')+'" -ExpectedSid '+$sid.Value+' -Nonce '+$nonce
    # S4U registration was denied by the hosted Task Scheduler. Use a supported
    # standard-account process API instead; do not modify existing desktop,
    # task, security-policy or account privileges to force a result.
    Add-Type -TypeDefinition (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'standard_account_launcher.cs') -Raw)
    # Negative hard-link case uses only an administrator-created synthetic sentinel.
    $sentinel=Join-Path $work 'hardlink-sentinel.txt'
    $hardlink=Join-Path $out 'hardlink-probe.txt'
    'HAGEMI_FIXTURE_SENTINEL' | Set-Content -LiteralPath $sentinel -Encoding Ascii
    try {
        New-Item -ItemType HardLink -Path $hardlink -Target $sentinel | Out-Null
        $rejected=$false
        try{[void][HagemiStandardLaunch]::ReadEvidence($hardlink)}
        catch [System.Management.Automation.MethodInvocationException]{
            if($_.Exception.InnerException -is [IO.InvalidDataException]){$rejected=$true}else{throw}
        }
        if(-not $rejected){throw 'Evidence hard-link was not refused'}
        Write-Host 'Synthetic external hard-link rejected before read PASS'
    }finally{
        if(Test-Path -LiteralPath $hardlink){Remove-Item -LiteralPath $hardlink -Force}
        if((Get-Content -LiteralPath $sentinel -Raw).Trim() -cne 'HAGEMI_FIXTURE_SENTINEL'){throw 'Synthetic sentinel changed'}
        Remove-Item -LiteralPath $sentinel -Force
    }
    $childStarted=$true
    $exitCode=[HagemiStandardLaunch]::Run($name,$env:COMPUTERNAME,$pw,$powershell,$argsLine,$work,$sid.Value)
    $log=Join-Path $out 'evidence.txt'
    $content=''
    $outputItem=Get-Item -LiteralPath $out -Force
    if(-not $outputItem.PSIsContainer -or ($outputItem.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Untrusted output directory shape'}
    if(Test-Path -LiteralPath $log){
        $item=Get-Item -LiteralPath $log -Force
        if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $item.Length -gt 131072){throw 'Untrusted evidence file shape'}
        $content=[HagemiStandardLaunch]::ReadEvidence($log)
    }
    if($content){Write-Host $content}
    if($exitCode -ne 0 -or $content -notmatch '(?m)^STANDARD_USER_TIP_PROBE_PASS\r?$'){
        throw "Standard account child failed, exit=$exitCode"
    }
    Write-Host 'Confirmed standard-user process success (noninteractive evidence only)'
} finally {
    $errors=@()
    if($null -ne $pw){$pw.Dispose()}
    if($childStarted -and -not [HagemiStandardLaunch]::ChildStopped){throw 'Child not confirmed stopped; preserving isolated runner fixture'}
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
    if($madeDir){
        try{
            $rootItem=Get-Item -LiteralPath $work -Force
            if($rootItem.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Unexpected fixture root link'}
            $outputPath=Join-Path $work 'output'
            $outputItems=@(Get-ChildItem -LiteralPath $work -Force | Where-Object {$_.Name -ceq 'output'})
            if($outputItems.Count -gt 1){throw 'Duplicate output directory'}
            if($outputItems.Count -eq 1){
                $outputItem=$outputItems[0]
                if(-not $outputItem.PSIsContainer -or ($outputItem.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Unexpected output directory link'}
                foreach($member in @(Get-ChildItem -LiteralPath $outputPath -Force)){
                    if($member.Name -cne 'evidence.txt' -or $member.PSIsContainer -or ($member.Attributes -band [IO.FileAttributes]::ReparsePoint)){
                        throw 'Unexpected standard-user output member; leave isolated fixture for disposal'
                    }
                    [HagemiStandardLaunch]::ValidateEvidenceFile($member.FullName)
                    Remove-Item -LiteralPath $member.FullName -Force
                }
                Remove-Item -LiteralPath $outputPath -Force
            }
            # Remaining paths were created only by the administrator from the verified artifact.
            Remove-Item -LiteralPath $work -Recurse -Force
        }catch{$errors+=($_.Exception.Message)}
    }
    if($errors.Count){throw ('Hosted fixture cleanup failures: '+($errors -join '; '))}
    Write-Host 'Owned account/profile/root cleanup and original administrator list/registry restored PASS'
}
Write-Host 'Evidence covers noninteractive standard Medium IL only, not physical Win+Space or production first-run'
