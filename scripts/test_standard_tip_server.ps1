param([Parameter(Mandatory=$true)][ValidateSet('Debug','Release')][string]$Config)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME'){
    throw 'Disposable hosted Windows runner required'
}
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 Windows PowerShell 5.1 required'}
Import-Module Microsoft.PowerShell.LocalAccounts -ErrorAction Stop
Add-Type -TypeDefinition (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'standard_account_launcher.cs') -Raw)
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if(-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted parent requires administrator token'}
    $ownerSid=$identity.User
}finally{$identity.Dispose()}
$program=[Environment]::GetFolderPath('ProgramFiles')
$product=Join-Path $program 'HagemiIME'
$marker=Join-Path $product 'runtime-ready.v1'
$setup=Join-Path $env:RUNNER_TEMP "hagemi-081-setup/$Config/HagemiIME-HostedSetup-Test.exe"
$binary=Join-Path $env:RUNNER_TEMP "hagemi-081-probe/$Config/HagemiIME-StandardRuntime-Probe.exe"
foreach($f in @($setup,$binary)){
    $item=Get-Item -LiteralPath $f -Force
    if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Invalid hosted fixture binary'}
}
if($Config -ceq 'Debug' -and (Test-Path -LiteralPath $product)){throw 'Product fixture root preexists'}
if(Test-Path -LiteralPath $marker){throw 'Readiness marker preexists'}
$nonce=[guid]::NewGuid().ToString('N')
$name='hmg'+$nonce.Substring(0,12)
$work=Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) ('HagemiTipServer-'+$nonce)
if((Test-Path -LiteralPath $work) -or (Get-LocalUser -Name $name -ErrorAction SilentlyContinue)){throw 'Fixture collision'}
$user=$null;$pw=$null;$madeDir=$false;$childStarted=$false;$installed=$false
function Setup([string]$verb){
    $p=Start-Process -FilePath $setup -ArgumentList $verb -PassThru
    try{
        if(-not $p.WaitForExit(180000)){$p.Kill();$p.WaitForExit();throw 'Owned setup process timed out'}
        if($p.ExitCode -ne 0){throw "Hosted fixture setup $verb exit $($p.ExitCode)"}
    }finally{$p.Dispose()}
}
function Probe([string]$verb,[uint32]$expected=0){
    $script:childStarted=$true
    $arguments='"'+$probe+'" '+$verb
    $rc=[HagemiStandardLaunch]::Run($name,$env:COMPUTERNAME,$pw,$probe,$arguments,$work,$sid.Value)
    if($rc -ne $expected){throw "Actual standard account probe $verb exit $rc expected $expected"}
    Write-Host "Actual standard account fixed runtime guard $verb exit $expected PASS"
}
try{
    $pw=ConvertTo-SecureString ('aZ9!'+[guid]::NewGuid().ToString('N')) -AsPlainText -Force
    $user=New-LocalUser -Name $name -Password $pw -AccountNeverExpires -PasswordNeverExpires -UserMayNotChangePassword
    $sid=$user.SID
    $usersSid=[Security.Principal.SecurityIdentifier]::new('S-1-5-32-545')
    if(-not @(Get-LocalGroupMember -SID $usersSid | Where-Object {$_.SID.Value -ceq $sid.Value}).Count){
        Add-LocalGroupMember -SID $usersSid -Member $user
    }
    if(@(Get-LocalGroupMember -SID ([Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')) | Where-Object {$_.SID.Value -ceq $sid.Value}).Count){throw 'Unexpected administrator account'}
    New-Item -ItemType Directory -Path $work | Out-Null
    $madeDir=$true
    $acl=New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true,$false)
    $acl.SetOwner($ownerSid)
    $inherit=[Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
    $prop=[Security.AccessControl.PropagationFlags]::None
    $allow=[Security.AccessControl.AccessControlType]::Allow
    foreach($principal in @($ownerSid,[Security.Principal.SecurityIdentifier]::new('S-1-5-18'))){
        $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($principal,[Security.AccessControl.FileSystemRights]::FullControl,$inherit,$prop,$allow))
    }
    $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($sid,[Security.AccessControl.FileSystemRights]::ReadAndExecute,$inherit,$prop,$allow))
    Set-Acl -LiteralPath $work -AclObject $acl
    $probe=Join-Path $work 'HagemiIME-StandardRuntime-Probe.exe'
    Copy-Item -LiteralPath $binary -Destination $probe
    if((Get-FileHash -LiteralPath $probe).Hash -cne (Get-FileHash -LiteralPath $binary).Hash){throw 'Probe copy digest differs'}
    $tipSource=Join-Path $PSScriptRoot 'test_installed_tip_child.ps1'
    $tipScript=Join-Path $work 'test_installed_tip_child.ps1'
    Copy-Item -LiteralPath $tipSource -Destination $tipScript
    if((Get-FileHash -LiteralPath $tipSource).Hash -cne (Get-FileHash -LiteralPath $tipScript).Hash){throw 'Fixture TIP script digest mismatch'}
    Probe '--absent'
    Probe '--seed-deploy-fresh' 51
    Probe '--installed-tip' 51
    Probe '--owned-server' 51
    Setup '--install'
    $installed=$true
    $before=(Get-FileHash -LiteralPath $marker).Hash
    Probe '--present'
    Probe '--seed-deploy-fresh'
    Write-Host 'Actual fresh standard profile: installed missing-only seed exact simplified/dual Shift bytes, native deploy exit 0 and core build files PASS'
    Probe '--seed-deploy-retry'
    Write-Host 'Actual existing disposable profile: seed preserved both customized files byte-for-byte, native deploy and build readback PASS'
    Probe '--installed-tip'
    Write-Host 'Actual installed targeted TIP append, unchanged language metadata/default and idempotence, disposable profile restoration PASS'
    Probe '--owned-server'
    Write-Host 'Actual installed server ready same standard SID/session and exact owned process pipe, stopped own job only PASS'
    Probe '--present'
    if((Get-FileHash -LiteralPath $marker).Hash -cne $before){throw 'Read-only child changed readiness marker'}
    Write-Host 'Actual true standard token read exact 89 generation and registered machine profile, denied marker write/delete/DACL/owner and private journal/lease read PASS'
    Setup '--uninstall'
    $installed=$false
    Probe '--absent'
    Probe '--seed-deploy-retry' 51
    Probe '--installed-tip' 51
    Probe '--owned-server' 51
}finally{
    $errors=@()
    if($childStarted -and -not [HagemiStandardLaunch]::ChildStopped){throw 'Child not confirmed stopped; preserve disposable fixture'}
    if($installed){try{Setup '--uninstall'}catch{$errors+=($_.Exception.Message)}}
    if($null -ne $pw){$pw.Dispose()}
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
            $item=Get-Item -LiteralPath $work -Force
            if($item.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Unexpected fixture root link'}
            $members=@(Get-ChildItem -LiteralPath $work -Force)
            $owned=@{'HagemiIME-StandardRuntime-Probe.exe'=$binary;'test_installed_tip_child.ps1'=(Join-Path $PSScriptRoot 'test_installed_tip_child.ps1')}
            if($members.Count -ne $owned.Count){throw 'Unexpected fixture inventory; preserve'}
            foreach($member in $members){
                if(-not $owned.ContainsKey($member.Name) -or $member.PSIsContainer -or ($member.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                   (Get-FileHash -LiteralPath $member.FullName).Hash -cne (Get-FileHash -LiteralPath $owned[$member.Name]).Hash){throw 'Unexpected fixture member; preserve'}
            }
            foreach($member in $members){Remove-Item -LiteralPath $member.FullName -Force}
            Remove-Item -LiteralPath $work
        }catch{$errors+=($_.Exception.Message)}
    }
    if($errors.Count){throw ('Hosted fixture cleanup failure: '+($errors -join '; '))}
}
Write-Host 'Actual standard account/profile cleanup and uninstalled guard absence PASS'
