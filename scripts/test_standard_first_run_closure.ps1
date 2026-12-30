# Hosted-only exact same-generation installation and ordinary account scenario.
param([Parameter(Mandatory=$true)][ValidatePattern('^[0-9a-f]{64}$')][string]$ManifestDigest,
      [switch]$OwnerLauncherTrial,[switch]$LockedDllRegression,[switch]$CuratedHosted,[switch]$CuratedOwnerTrial,[ValidatePattern('^[0-9a-f]{64}$')][string]$ExpectedSetupDigest)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME'){throw 'Disposable hosted runner required'}
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 PowerShell 5.1 required'}
if($CuratedHosted -and ($OwnerLauncherTrial -or $CuratedOwnerTrial -or $LockedDllRegression -or $ExpectedSetupDigest)){throw 'Curated hosted fixture is separate'}
if($CuratedHosted -and $env:GITHUB_REF_NAME -cne 'ai/HAGEMI-IME-102-CURATED-NATIVE-CLOSURE' -and $env:GITHUB_HEAD_REF -cne 'ai/HAGEMI-IME-102-CURATED-NATIVE-CLOSURE'){throw 'Dedicated curated hosted branch required'}
if($CuratedOwnerTrial -and ($OwnerLauncherTrial -or $LockedDllRegression -or -not $ExpectedSetupDigest)){throw 'Curated owner fixture requires its own exact digest and mode'}
if($CuratedOwnerTrial -and $env:GITHUB_REF_NAME -cne 'ai/HAGEMI-IME-103-CURATED-OWNER-TRIAL' -and $env:GITHUB_HEAD_REF -cne 'ai/HAGEMI-IME-103-CURATED-OWNER-TRIAL'){
    . (Join-Path $PSScriptRoot 'curated_owner_retention_gate.ps1')
    if(-not (Test-CuratedOwnerRetentionDispatch)){throw 'Dedicated curated owner branch or exact approved retention required'}
}
$ownerMode=$OwnerLauncherTrial -or $CuratedOwnerTrial
$curatedMode=$CuratedHosted -or $CuratedOwnerTrial
$memberCount=91
if($curatedMode){$memberCount=92}
if($LockedDllRegression -and -not $OwnerLauncherTrial){throw 'Locked DLL regression requires exact owner trial mode'}
if($LockedDllRegression -and $env:GITHUB_REF_NAME -cne 'ai/HAGEMI-IME-098-OWNER-LOCKED-DLL' -and $env:GITHUB_HEAD_REF -cne 'ai/HAGEMI-IME-098-OWNER-LOCKED-DLL'){throw 'Locked DLL regression requires dedicated hosted review branch'}
Import-Module Microsoft.PowerShell.LocalAccounts -ErrorAction Stop
Add-Type -TypeDefinition (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'standard_account_launcher.cs') -Raw)
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if(-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted parent requires administrator token'}
    $ownerSid=$identity.User
}finally{$identity.Dispose()}
if($CuratedOwnerTrial){
    $setup=Join-Path $env:RUNNER_TEMP 'hagemi-103-bootstrap/Release/HagemiIME-HostedBootstrap.exe'
}elseif($OwnerLauncherTrial){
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
    if($ownerMode -and (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ExpectedSetupDigest){throw 'Owner trial setup digest mismatch'}
}
function Setup([string]$verb,[int]$Expected=0){
    Assert-OwnerSetupDigest
    if($ownerMode){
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
        if($p.ExitCode -ne $Expected){throw "Native setup $verb exit $($p.ExitCode), expected $Expected"}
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
        if($curatedMode){$arguments+=' -CuratedHosted'}
        $childStarted=$true
        $rc=[HagemiStandardLaunch]::RunContained($name,$env:COMPUTERNAME,$pw,$ps,$arguments,$work,$sid.Value)
        if(-not [HagemiStandardLaunch]::ChildStopped){throw 'Contained scenario descendants not confirmed exited'}
        if($rc -ne 0){
            $err=[HagemiStandardLaunch]::ReadEvidence($failure)
            throw "Actual standard first-run scenario $scenario failed exit $rc; $err"
        }
        Write-Host "Actual standard ${scenario}: protected $memberCount generation, exact candidate launcher, exact seed/config bytes, simultaneous fixed TIP and verified ready service, same-PID retry, changed compiled configuration, negative control and actual deployer recovery PASS"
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
# The owner binary itself has no fault-injection hook. An independent hosted
# PowerShell process holds each authentic DLL without delete sharing.
function Assert-LockedPayload {
    $reference=Join-Path $env:RUNNER_TEMP 'hagemi-087-evidence/generation.manifest'
    if((Get-FileHash -LiteralPath $reference -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ManifestDigest -or
       (Get-FileHash -LiteralPath (Join-Path $active 'generation.manifest') -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ManifestDigest){throw 'Locked test manifest mismatch'}
    $rows=@(Get-Content -LiteralPath $reference)
    if($rows.Count -ne 92 -or $rows[0] -cne 'HAGEMI-GENERATION-1'){throw 'Locked test manifest header/count'}
    $expected=@('generation.manifest')
    foreach($row in $rows[1..91]){
        $part=$row -split "`t"
        if($part.Count -ne 3 -or $part[0] -cnotmatch '^[0-9a-f]{64}$' -or
           $part[1] -cnotmatch '^[1-9][0-9]*$' -or
           $part[2] -cnotmatch '^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$' -or
           @($part[2] -split '/' | Where-Object {$_ -in @('.','..')}).Count){throw 'Locked test invalid manifest row'}
        $path=Join-Path $active $part[2]
        $current=$active
        foreach($segment in $part[2] -split '/'){
            $current=Join-Path $current $segment
            if((Get-Item -LiteralPath $current -Force).Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Locked test linked member'}
        }
        $item=Get-Item -LiteralPath $path -Force
        if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           $item.Length -ne [uint64]$part[1] -or
           (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() -cne $part[0]){throw 'Locked test member mismatch'}
        $expected+=$part[2]
    }
    $actual=@(Get-ChildItem -LiteralPath $active -Recurse -Force)
    if(@($actual | Where-Object {$_.Attributes -band [IO.FileAttributes]::ReparsePoint}).Count){throw 'Locked test unexpected reparse point'}
    $files=@($actual | Where-Object {-not $_.PSIsContainer} | ForEach-Object {$_.FullName.Substring($active.Length+1).Replace('\','/')})
    if($files.Count -ne 92 -or @(Compare-Object $expected $files -CaseSensitive).Count){throw 'Locked test inventory mismatch'}
    foreach($leaf in @('parked','staged','.incoming-copy')){
        if(Test-Path -LiteralPath (Join-Path $product $leaf)){throw 'Locked test transient residue'}
    }
    if([IO.File]::ReadAllText($marker,[Text.Encoding]::ASCII) -cne ("HAGEMI-RUNTIME-READY-1`n"+$ManifestDigest+"`n")){throw 'Locked test readiness mismatch'}
}
function Assert-LockedRegistration {
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    $profile='{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
    $languages=@('0x00000404','0x00000804','0x00000c04','0x00001004','0x00001404')
    foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
        $machine=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,$view)
        $user=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser,$view)
        try{
            $com="Software\Classes\CLSID\$clsid"
            $tip="Software\Microsoft\CTF\TIP\$clsid"
            foreach($path in @($com,$tip)){
                $shadow=$user.OpenSubKey($path)
                if($null -ne $shadow){$shadow.Dispose();throw 'Locked test unexpected user shadow'}
            }
            $server=$machine.OpenSubKey("$com\InprocServer32")
            $lr=$machine.OpenSubKey("$tip\LanguageProfile")
            try{
                $dll=if($view -eq [Microsoft.Win32.RegistryView]::Registry64){'x64\HagemiIMEx64.dll'}else{'x86\HagemiIME.dll'}
                if($null -eq $server -or $null -eq $lr -or
                   [string]$server.GetValue('') -ine (Join-Path $active $dll) -or
                   [string]$server.GetValue('ThreadingModel') -cne 'Apartment' -or
                   @(Compare-Object $languages @($lr.GetSubKeyNames()) -CaseSensitive).Count){throw 'Locked test registration mismatch'}
                foreach($lang in $languages){
                    $key=$lr.OpenSubKey($lang)
                    try{
                        if($null -eq $key -or @(Compare-Object @($profile) @($key.GetSubKeyNames()) -CaseSensitive).Count){throw 'Locked test profile mismatch'}
                        $leaf=$key.OpenSubKey($profile)
                        try{if($null -eq $leaf -or $leaf.SubKeyCount -ne 0){throw 'Locked test profile leaf mismatch'}}finally{if($null -ne $leaf){$leaf.Dispose()}}
                    }finally{if($null -ne $key){$key.Dispose()}}
                }
            }finally{if($null -ne $server){$server.Dispose()};if($null -ne $lr){$lr.Dispose()}}
        }finally{$machine.Dispose();$user.Dispose()}
    }
}
function Exercise-LockedDll([string]$Arch){
    if(-not $LockedDllRegression -or $Arch -notin @('x86','x64') -or -not [HagemiStandardLaunch]::ChildStopped){throw 'Locked test scope/child gate'}
    Assert-LockedPayload
    Assert-LockedRegistration
    $journal=Join-Path $product 'journal.v1'
    $old=@(Get-Content -LiteralPath $journal)
    if($old.Count -ne 8 -or $old[0] -cne 'HAGEMI-INSTALL-JOURNAL-1' -or $old[5] -cnotmatch '^[0-9a-f]{32}$'){throw 'Locked test prior journal invalid'}
    $relative=if($Arch -ceq 'x64'){'x64\HagemiIMEx64.dll'}else{'x86\HagemiIME.dll'}
    $dll=Join-Path $active $relative
    $dllHash=(Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant()
    $readyHash=(Get-FileHash -LiteralPath $marker -Algorithm SHA256).Hash
    $holder=[IO.File]::Open($dll,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
    try{
        Setup '--uninstall' 5
        $after=@(Get-Content -LiteralPath $journal)
        if($after.Count -ne 8 -or $after[0] -cne 'HAGEMI-INSTALL-JOURNAL-1' -or $after[1] -cne 'r' -or $after[2] -cne 'b' -or $after[3] -cne 'b' -or $after[4] -cne '0' -or
           $after[5] -cnotmatch '^[0-9a-f]{32}$' -or $after[5] -ceq $old[5] -or
           $after[6] -cne $ManifestDigest -or $after[7] -cne '-'){throw 'Locked test exact reverted remove journal mismatch'}
        if((Get-FileHash -LiteralPath $marker -Algorithm SHA256).Hash -cne $readyHash){throw 'Locked test marker changed'}
        Assert-LockedPayload
        Assert-LockedRegistration
    }finally{$holder.Dispose()}
    Write-Host "Actual 91-member $Arch DLL sharing conflict exit=5; exact rollback and dual-view registration restored PASS"
    return [ordered]@{architecture=$Arch;dll_sha256=$dllHash;exit_code=5;reverted=$true;all_91_members_unchanged=$true;readiness_unchanged=$true;registration_restored=$true}
}
$lockedEvidence=@()
$lastRollbackNonce=$null
$sentinel=$null
$sentinelRoot=$null
$sentinelHash=$null
$installed=$false
try{
    Setup '--verify-payload'
    if($curatedMode){Assert-OwnerRegistrationAbsent}
    if($ownerMode){
        Assert-OwnerRegistrationAbsent
        $gui=Join-Path $PSScriptRoot 'test_owner_trial_ui.ps1'
        $guiMode=@{OwnerLauncherTrial=$true}
        if($CuratedOwnerTrial){$guiMode=@{CuratedOwnerTrial=$true}}
        & $gui -Setup $setup -Choice Cancel @guiMode -ExpectedManifest $ManifestDigest -ExpectedSetupDigest $ExpectedSetupDigest
        if(Test-Path -LiteralPath $product){throw 'Cancel changed product root'}
        Assert-OwnerRegistrationAbsent
        Write-Host 'Actual GUI Cancel left product root and HKLM/HKCU COM/TIP in both views absent PASS'
        & $gui -Setup $setup -Choice Install @guiMode -ExpectedManifest $ManifestDigest -ExpectedSetupDigest $ExpectedSetupDigest
        $installed=$true
        Assert-OwnerSetupDigest
    }else{Setup '--install';$installed=$true}
    if((Get-FileHash -LiteralPath (Join-Path $active 'generation.manifest')).Hash.ToLowerInvariant() -cne $ManifestDigest){throw 'Installed exact generation mismatch'}
    if(@(Get-ChildItem -LiteralPath $active -File -Recurse -Force).Count -ne ($memberCount+1)){throw 'Installed member count mismatch'}
    if($curatedMode){
        if((Get-FileHash -LiteralPath (Join-Path $active 'x64/data/luna_pinyin.schema.yaml')).Hash.ToLowerInvariant() -cne 'bffe5927ffe6eb295ada3833c6bea74136c5f2ce8428a1d655658f69fc9ee2f0' -or (Get-FileHash -LiteralPath (Join-Path $active 'x64/data/hagemi_modern_curated.dict.yaml')).Hash.ToLowerInvariant() -cne 'e5963640d819465237f63344caff1a9c56435ccb39bd45cdcb1d366624452f72'){throw 'Installed curated data mismatch'}
    }
    $before=(Get-FileHash -LiteralPath $marker).Hash
    foreach($scenario in @('fresh','existing')){Exercise $scenario}
    if((Get-FileHash -LiteralPath $marker).Hash -cne $before){throw 'Ordinary account changed protected marker'}
    if($LockedDllRegression){
        # Parent synthetic user data, deliberately outside every installation slot.
        # Only a freshly created fixture in this disposable hosted session is used.
        $sentinelRoot=Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'HagemiIME'
        if(Test-Path -LiteralPath $sentinelRoot){throw 'Existing hosted parent profile refused for sentinel fixture'}
        $rime=Join-Path $sentinelRoot 'Rime'
        [void](New-Item -ItemType Directory -Path $rime)
        $sentinel=Join-Path $rime 'fixture.userdb'
        $stream=[IO.File]::Open($sentinel,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
        try{
            $bytes=[Text.Encoding]::ASCII.GetBytes('synthetic-locked-dll-userdb')
            $stream.Write($bytes,0,$bytes.Length)
        }finally{$stream.Dispose()}
        $sentinelHash=(Get-FileHash -LiteralPath $sentinel -Algorithm SHA256).Hash
        foreach($arch in @('x64','x86')){
            $lockedEvidence+=Exercise-LockedDll $arch
            if((Get-FileHash -LiteralPath $sentinel -Algorithm SHA256).Hash -cne $sentinelHash){throw 'Locked test user sentinel changed'}
        }
        $lastRollbackNonce=(@(Get-Content -LiteralPath (Join-Path $product 'journal.v1')))[5]
        if($lastRollbackNonce -cnotmatch '^[0-9a-f]{32}$'){throw 'Locked test invalid last rollback nonce'}
    }
    Setup '--uninstall';$installed=$false
    if((Test-Path -LiteralPath $active) -or (Test-Path -LiteralPath $marker)){throw 'Uninstall left active generation or readiness marker'}
    Assert-OwnerSetupDigest
    if($ownerMode -or $curatedMode){Assert-OwnerRegistrationAbsent;Write-Host 'Actual uninstall left both HKLM/HKCU registration views absent PASS'}
    if($LockedDllRegression){
        foreach($leaf in @('parked','staged','.incoming-copy')){
            if(Test-Path -LiteralPath (Join-Path $product $leaf)){throw 'Locked test generation residue'}
        }
        if(@(Get-ChildItem -LiteralPath $program -Directory -Filter 'HagemiIME.Payload-*').Count){throw 'Locked test source residue'}
        $terminal=@(Get-Content -LiteralPath (Join-Path $product 'journal.v1'))
        if($terminal.Count -ne 8 -or $terminal[0] -cne 'HAGEMI-INSTALL-JOURNAL-1' -or $terminal[1] -cne 'r' -or $terminal[2] -cne 'f' -or $terminal[3] -cne 'c' -or $terminal[4] -cne '2' -or $terminal[5] -cnotmatch '^[0-9a-f]{32}$' -or $terminal[5] -ceq $lastRollbackNonce -or $terminal[6] -cne $ManifestDigest -or $terminal[7] -cne '-'){throw 'Locked test final committed removal mismatch'}
        if($lockedEvidence.Count -ne 2 -or (Get-FileHash -LiteralPath $sentinel -Algorithm SHA256).Hash -cne $sentinelHash){throw 'Locked test final evidence mismatch'}
        $report=[ordered]@{scope='hosted_owner_91_locked_dll_read_handles';review_commit=$env:GITHUB_SHA;manifest_sha256=$ManifestDigest;setup_sha256=$ExpectedSetupDigest;cases=$lockedEvidence;removal_after_release=$true;all_generation_slots_absent=$true;both_registry_views_absent=$true;synthetic_userdb_preserved=$true;production_release_ready=$false;loaded_image_section_verified=$false;reboot_verified=$false}
        $out=Join-Path $env:RUNNER_TEMP 'hagemi-087-evidence/locked-dll.json'
        if(Test-Path -LiteralPath $out){throw 'Locked test report already exists'}
        [IO.File]::WriteAllText($out,($report|ConvertTo-Json -Depth 6 -Compress)+[Environment]::NewLine,[Text.UTF8Encoding]::new($false))
        Write-Host 'Actual owner 91 x86/x64 locked DLL rollback, release then removal, synthetic userdb preserved PASS'
    }
    Write-Host "Actual exact $memberCount generation installed, verified ordinary accounts and removed PASS" 
}finally{
    if($installed){
        if(-not [HagemiStandardLaunch]::ChildStopped){throw 'Owned descendants unconfirmed; refuse uninstall'}
        Setup '--uninstall'
    }
    if($null -ne $sentinel -and $null -ne $sentinelHash){
        if((Get-FileHash -LiteralPath $sentinel -Algorithm SHA256).Hash -cne $sentinelHash){throw 'Refusing cleanup of changed parent sentinel'}
        $rime=Split-Path -Parent $sentinel
        if(@(Get-ChildItem -LiteralPath $rime -Force).Count -ne 1 -or
           @(Get-ChildItem -LiteralPath $sentinelRoot -Force).Count -ne 1 -or
           ((Get-Item -LiteralPath $sentinel -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           ((Get-Item -LiteralPath $rime -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) -or
           ((Get-Item -LiteralPath $sentinelRoot -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Parent sentinel inventory/link changed'}
        Remove-Item -LiteralPath $sentinel
        [IO.Directory]::Delete($rime)
        [IO.Directory]::Delete($sentinelRoot)
    }
}
