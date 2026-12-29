# Hosted-only exact same-generation installation and ordinary account scenario.
param([Parameter(Mandatory=$true)][ValidatePattern('^[0-9a-f]{64}$')][string]$ManifestDigest,
      [switch]$OwnerLauncherTrial,[ValidatePattern('^[0-9a-f]{64}$')][string]$ExpectedSetupDigest)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME'){throw 'Disposable hosted runner required'}
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 PowerShell 5.1 required'}
Import-Module Microsoft.PowerShell.LocalAccounts -ErrorAction Stop
Add-Type -TypeDefinition (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'standard_account_launcher.cs') -Raw)
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if(-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted parent requires administrator token'}
    $ownerSid=$identity.User
}finally{$identity.Dispose()}
if($OwnerLauncherTrial){
    if(-not $ExpectedSetupDigest){throw 'Owner trial requires exact setup binary digest'}
    $setup=Join-Path $env:RUNNER_TEMP 'hagemi-089-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
}else{
    if($ExpectedSetupDigest){throw 'Owner digest requires owner trial mode'}
    $setup=Join-Path $env:RUNNER_TEMP 'hagemi-087-setup/Release/HagemiIME-HostedSetup-Test.exe'
}
$binary=Join-Path $env:RUNNER_TEMP 'hagemi-087-probe/Release/HagemiIME-FirstRun-Closure-Probe.exe'
$childSource=Join-Path $PSScriptRoot 'test_first_run_closure_child.ps1'
$ps=Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell\v1.0\powershell.exe'
$program=[Environment]::GetFolderPath('ProgramFiles')
$product=Join-Path $program 'HagemiIME'
$marker=Join-Path $product 'runtime-ready.v1'
$active=Join-Path $product 'active'
if(Test-Path -LiteralPath $product){throw 'Product root preexists; refusing fixture'}
foreach($f in @($setup,$binary,$childSource,$ps)){
    $item=Get-Item -LiteralPath $f -Force
    if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Invalid fixture input'}
}
# Observe the same product-only dual-view COM/TIP keys as the historical owner test.
function Assert-OwnerRegistrationAbsent {
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
        foreach($hive in @([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryHive]::CurrentUser)){
            $key=[Microsoft.Win32.RegistryKey]::OpenBaseKey($hive,$view)
            try{
                foreach($path in @("Software\Classes\CLSID\$clsid","Software\Microsoft\CTF\TIP\$clsid")){
                    $existing=$key.OpenSubKey($path)
                    if($null -ne $existing){$existing.Dispose();throw 'Unexpected product registration'}
                }
            }finally{$key.Dispose()}
        }
    }
}
function Assert-OwnerSetupDigest {
    if($OwnerLauncherTrial -and (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ExpectedSetupDigest){throw 'Owner trial setup digest mismatch'}
}
function Setup([string]$verb){
    Assert-OwnerSetupDigest
    if($OwnerLauncherTrial){
        $si=[Diagnostics.ProcessStartInfo]::new()
        $si.FileName=$setup;$si.Arguments=$verb;$si.UseShellExecute=$false
        $si.WorkingDirectory=Split-Path -Parent $setup
        foreach($key in @('GITHUB_ACTIONS','RUNNER_ENVIRONMENT','RUNNER_OS','GITHUB_REPOSITORY')){
            [void]$si.EnvironmentVariables.Remove($key)
        }
        $p=[Diagnostics.Process]::Start($si)
    }else{$p=Start-Process -FilePath $setup -ArgumentList $verb -PassThru}
    try{
        if(-not $p.WaitForExit(180000)){$p.Kill();$p.WaitForExit();throw 'Owned setup timeout'}
        if($p.ExitCode -ne 0){throw "Native setup $verb exit $($p.ExitCode)"}
    }finally{$p.Dispose()}
    Assert-OwnerSetupDigest
}
function Exercise([string]$scenario){
    $nonce=[guid]::NewGuid().ToString('N')
    $name='hmg'+$nonce.Substring(0,12)
    $work=Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) ('HagemiClosure-'+$nonce)
    if((Test-Path -LiteralPath $work) -or (Get-LocalUser -Name $name -ErrorAction SilentlyContinue)){throw 'Fixture collision'}
    $user=$null;$pw=$null;$madeDir=$false;$childStarted=$false
    $inherit=[Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
    $prop=[Security.AccessControl.PropagationFlags]::None
    $allow=[Security.AccessControl.AccessControlType]::Allow
    try{
        $pw=ConvertTo-SecureString ('aZ9!'+[guid]::NewGuid().ToString('N')) -AsPlainText -Force
        $user=New-LocalUser -Name $name -Password $pw -AccountNeverExpires -PasswordNeverExpires -UserMayNotChangePassword
        $sid=$user.SID
        $usersSid=[Security.Principal.SecurityIdentifier]::new('S-1-5-32-545')
        if(-not @(Get-LocalGroupMember -SID $usersSid | Where-Object {$_.SID.Value -ceq $sid.Value}).Count){Add-LocalGroupMember -SID $usersSid -Member $user}
        if(@(Get-LocalGroupMember -SID ([Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')) | Where-Object {$_.SID.Value -ceq $sid.Value}).Count){throw 'Unexpected admin fixture'}
        New-Item -ItemType Directory -Path $work | Out-Null
        $madeDir=$true
        $acl=New-Object Security.AccessControl.DirectorySecurity
        $acl.SetAccessRuleProtection($true,$false);$acl.SetOwner($ownerSid)
        foreach($principal in @($ownerSid,[Security.Principal.SecurityIdentifier]::new('S-1-5-18'))){
            $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($principal,[Security.AccessControl.FileSystemRights]::FullControl,$inherit,$prop,$allow))
        }
        $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($sid,[Security.AccessControl.FileSystemRights]::ReadAndExecute,$inherit,$prop,$allow))
        Set-Acl -LiteralPath $work -AclObject $acl
        $probe=Join-Path $work 'HagemiIME-FirstRun-Closure-Probe.exe'
        $script=Join-Path $work 'test_first_run_closure_child.ps1'
        $failure=Join-Path $work 'failure.txt'
        Copy-Item -LiteralPath $binary -Destination $probe
        Copy-Item -LiteralPath $childSource -Destination $script
        foreach($pair in @(@($binary,$probe),@($childSource,$script))){
            if((Get-FileHash -LiteralPath $pair[0]).Hash -cne (Get-FileHash -LiteralPath $pair[1]).Hash){throw 'Protected probe input digest mismatch'}
        }
        [IO.File]::WriteAllText($failure,'',[Text.UTF8Encoding]::new($false))
        $fa=Get-Acl -LiteralPath $failure
        $fa.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($sid,[Security.AccessControl.FileSystemRights]'Read,Write',[Security.AccessControl.AccessControlType]::Allow))
        Set-Acl -LiteralPath $failure -AclObject $fa
        $arguments='"'+$ps+'" -NoLogo -NoProfile -NonInteractive -File "'+$script+'" -Scenario '+$scenario
        $childStarted=$true
        $rc=[HagemiStandardLaunch]::RunContained($name,$env:COMPUTERNAME,$pw,$ps,$arguments,$work,$sid.Value)
        if(-not [HagemiStandardLaunch]::ChildStopped){throw 'Contained scenario descendants not confirmed exited'}
        if($rc -ne 0){
            $err=[HagemiStandardLaunch]::ReadEvidence($failure)
            throw "Actual standard first-run scenario $scenario failed exit $rc; $err"
        }
        Write-Host "Actual standard ${scenario}: protected 91 generation, production candidate launcher, exact seed/config bytes, simultaneous fixed TIP and verified ready service, same-PID retry, changed compiled configuration, negative control and actual deployer recovery PASS"
        Write-Host "Actual own contained job descendants exited before uninstall PASS"
    }finally{
        $errors=@()
        if($childStarted -and -not [HagemiStandardLaunch]::ChildStopped){throw 'Owned descendants not confirmed stopped; preserve fixture'}
        if($null -ne $pw){$pw.Dispose()}
        if($null -ne $user){
            try{
                $ownedSid=$user.SID.Value
                for($i=0;$i -lt 40;$i++){
                    $profiles=@(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$ownedSid'")
                    if(-not @($profiles | Where-Object {$_.Loaded}).Count){break}
                    Start-Sleep -Milliseconds 500
                }
                foreach($p in $profiles){
                    if($p.SID -cne $ownedSid -or $p.Special -or $p.Loaded){throw 'Owned profile not safe to remove'}
                    Remove-CimInstance -InputObject $p
                }
                if(@(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$ownedSid'").Count){throw 'Owned profile remains'}
            }catch{$errors+=($_.Exception.Message)}
            try{
                Remove-LocalUser -SID $user.SID
                if(Get-LocalUser -SID $user.SID -ErrorAction SilentlyContinue){throw 'Owned account remains'}
            }catch{$errors+=($_.Exception.Message)}
        }
        if($madeDir){
            try{
                if((Get-Item -LiteralPath $work -Force).Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Unexpected fixture root link'}
                $members=@(Get-ChildItem -LiteralPath $work -Force)
                if($members.Count -ne 3){throw 'Unexpected owned fixture inventory'}
                foreach($member in $members){
                    if($member.PSIsContainer -or ($member.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Unsafe fixture member'}
                    switch -CaseSensitive ($member.Name){
                        'HagemiIME-FirstRun-Closure-Probe.exe' {if((Get-FileHash -LiteralPath $member.FullName).Hash -cne (Get-FileHash -LiteralPath $binary).Hash){throw 'Probe changed'}}
                        'test_first_run_closure_child.ps1' {if((Get-FileHash -LiteralPath $member.FullName).Hash -cne (Get-FileHash -LiteralPath $childSource).Hash){throw 'Script changed'}}
                        'failure.txt' {[HagemiStandardLaunch]::ValidateEvidenceFile($member.FullName)}
                        default {throw 'Unexpected fixture member'}
                    }
                }
                foreach($member in $members){Remove-Item -LiteralPath $member.FullName -Force}
                Remove-Item -LiteralPath $work
            }catch{$errors+=($_.Exception.Message)}
        }
        if($errors.Count){throw ('Fixture cleanup failure: '+($errors -join '; '))}
    }
}
$installed=$false
try{
    Setup '--verify-payload'
    if($OwnerLauncherTrial){
        Assert-OwnerRegistrationAbsent
        $gui=Join-Path $PSScriptRoot 'test_owner_trial_ui.ps1'
        & $gui -Setup $setup -Choice Cancel -OwnerLauncherTrial -ExpectedManifest $ManifestDigest -ExpectedSetupDigest $ExpectedSetupDigest
        if(Test-Path -LiteralPath $product){throw 'Cancel changed product root'}
        Assert-OwnerRegistrationAbsent
        Write-Host 'Actual GUI Cancel left product root and HKLM/HKCU COM/TIP in both views absent PASS'
        & $gui -Setup $setup -Choice Install -OwnerLauncherTrial -ExpectedManifest $ManifestDigest -ExpectedSetupDigest $ExpectedSetupDigest
        $installed=$true
        Assert-OwnerSetupDigest
    }else{Setup '--install';$installed=$true}
    if((Get-FileHash -LiteralPath (Join-Path $active 'generation.manifest')).Hash.ToLowerInvariant() -cne $ManifestDigest){throw 'Installed exact generation mismatch'}
    if(@(Get-ChildItem -LiteralPath $active -File -Recurse -Force).Count -ne 92){throw 'Installed member count mismatch'}
    $before=(Get-FileHash -LiteralPath $marker).Hash
    foreach($scenario in @('fresh','existing')){Exercise $scenario}
    if((Get-FileHash -LiteralPath $marker).Hash -cne $before){throw 'Ordinary account changed protected marker'}
    Setup '--uninstall';$installed=$false
    if((Test-Path -LiteralPath $active) -or (Test-Path -LiteralPath $marker)){throw 'Uninstall left active generation or readiness marker'}
    Assert-OwnerSetupDigest
    if($OwnerLauncherTrial){Assert-OwnerRegistrationAbsent;Write-Host 'Actual owner uninstall left both HKLM/HKCU registration views absent PASS'}
    Write-Host 'Actual exact 91 generation installed, verified ordinary accounts and removed PASS'
}finally{
    if($installed){
        if(-not [HagemiStandardLaunch]::ChildStopped){throw 'Owned descendants unconfirmed; refuse uninstall'}
        Setup '--uninstall'
    }
}
