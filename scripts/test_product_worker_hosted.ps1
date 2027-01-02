param([Parameter(Mandatory=$true)][ValidateSet('Debug','Release')][string]$Config,
      [switch]$ActualNativeServer)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted' -or
   $env:RUNNER_OS -cne 'Windows' -or $env:GITHUB_REPOSITORY -cne 'seventeenlyc/Hagemi_IME'){
    throw 'Disposable GitHub-hosted Windows required'
}
if(-not [Environment]::Is64BitProcess -or $PSVersionTable.PSVersion.Major -ne 5){throw 'x64 PowerShell 5.1 required'}
Import-Module Microsoft.PowerShell.LocalAccounts -ErrorAction Stop
Add-Type -TypeDefinition (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'standard_account_launcher.cs') -Raw)
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if(-not ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){throw 'Hosted parent requires administrator token'}
}finally{$identity.Dispose()}
$root=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME'
$nonce=[guid]::NewGuid().ToString('N')
$outside=Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) ('HagemiWorkerProbe-'+$nonce)
$name='hmg'+$nonce.Substring(0,12)
if((Test-Path -LiteralPath $root) -or (Test-Path -LiteralPath $outside) -or
   (Get-LocalUser -Name $name -ErrorAction SilentlyContinue)){throw 'Fixture collision; no existing product touched'}
$build=Join-Path $env:RUNNER_TEMP "hagemi-product-worker/$Config"
$hostExe=Join-Path $build 'test_windows_product_worker_host.exe'
$workerExe=Join-Path $build 'hagemi_worker.exe'
$dependencyFiles=@()
if($ActualNativeServer){
    if($Config -cne 'Release'){throw 'Native upstream server is built in Release only'}
    $repo=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
    $nativeOutput=Join-Path $repo 'vendor/weasel/output'
    $hostExe=Join-Path $nativeOutput 'WeaselServer.exe'
    # The normal hosted bridge uses a provider fixture at output/hagemi_worker.exe.
    # The actual production Worker is always separately built in this directory.
    $workerExe=Join-Path $repo 'build-native-components/Release/hagemi_worker.exe'
    $dependencyFiles=@(@('rime.dll','WinSparkle.dll') | ForEach-Object {Join-Path $nativeOutput $_})
}
foreach($file in (@($hostExe,$workerExe)+$dependencyFiles)){
    $item=Get-Item -LiteralPath $file -Force
    if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Invalid build file'}
}
$hostHash=(Get-FileHash -LiteralPath $hostExe -Algorithm SHA256).Hash
$workerHash=(Get-FileHash -LiteralPath $workerExe -Algorithm SHA256).Hash
$admin=[Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')
$system=[Security.Principal.SecurityIdentifier]::new('S-1-5-18')
$user=$null;$pw=$null;$childStarted=$false;$lifecycleStarted=$false
$ownedDirs=[Collections.Generic.List[string]]::new()
$ownedFiles=[Collections.Generic.List[object]]::new()
function New-OwnedDirectory([string]$path,[bool]$protect){
    if(Test-Path -LiteralPath $path){throw 'Fixture path collision'}
    New-Item -ItemType Directory -Path $path | Out-Null
    $ownedDirs.Add($path)
    $acl=Get-Acl -LiteralPath $path
    $acl.SetOwner($admin)
    if($protect){
        $acl.SetAccessRuleProtection($true,$false)
        foreach($r in @($acl.Access)){[void]$acl.RemoveAccessRuleSpecific($r)}
        $inherit=[Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
        foreach($principal in @($admin,$system,$user.SID)){
            $rights=if($principal -eq $user.SID){[Security.AccessControl.FileSystemRights]::ReadAndExecute}else{[Security.AccessControl.FileSystemRights]::FullControl}
            $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($principal,$rights,$inherit,
               [Security.AccessControl.PropagationFlags]::None,[Security.AccessControl.AccessControlType]::Allow))
        }
    }
    Set-Acl -LiteralPath $path -AclObject $acl
}
function Copy-OwnedFile([string]$source,[string]$target,[string]$hash){
    if(Test-Path -LiteralPath $target){throw 'Fixture file collision'}
    Copy-Item -LiteralPath $source -Destination $target
    $ownedFiles.Add(@{Path=$target;Hash=$hash})
    $acl=Get-Acl -LiteralPath $target
    $acl.SetOwner($admin)
    Set-Acl -LiteralPath $target -AclObject $acl
    if((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -cne $hash){throw 'Exact copy digest mismatch'}
}
function Copy-NativeDependencies([string]$layout){
    foreach($dep in $dependencyFiles){
        $hash=(Get-FileHash -LiteralPath $dep -Algorithm SHA256).Hash
        Copy-OwnedFile $dep (Join-Path $layout (Split-Path -Leaf $dep)) $hash
    }
}
function Run-Probe([string]$exe,[string]$arguments,[int]$expected){
    $script:childStarted=$true
    $cmd='"'+$exe+'" '+$arguments
    $rc=[HagemiStandardLaunch]::RunContained($name,$env:COMPUTERNAME,$pw,$exe,$cmd,(Split-Path -Parent $exe),$user.SID.Value)
    if($rc -ne $expected){throw "Actual standard user product Worker probe exit $rc expected $expected"}
    if(-not [HagemiStandardLaunch]::ChildStopped){throw "Contained fixture process tree was not drained"}
}
try{
    $pw=ConvertTo-SecureString ('aZ9!'+[guid]::NewGuid().ToString('N')) -AsPlainText -Force
    $user=New-LocalUser -Name $name -Password $pw -AccountNeverExpires -PasswordNeverExpires -UserMayNotChangePassword
    $users=[Security.Principal.SecurityIdentifier]::new('S-1-5-32-545')
    if(-not @(Get-LocalGroupMember -SID $users | Where-Object {$_.SID.Value -ceq $user.SID.Value}).Count){Add-LocalGroupMember -SID $users -Member $user}
    if(@(Get-LocalGroupMember -SID $admin | Where-Object {$_.SID.Value -ceq $user.SID.Value}).Count){throw 'Fixture account unexpectedly administrative'}

    New-OwnedDirectory $outside $true
    $outsideHost=Join-Path $outside 'WeaselServer.exe'
    Copy-OwnedFile $hostExe $outsideHost $hostHash
    Copy-NativeDependencies $outside
    if($ActualNativeServer){
        Run-Probe $outsideHost '--hagemi-ai-worker-status' 5
        Run-Probe $outsideHost '--hagemi-ai-worker-status /q' 87
        Run-Probe $outsideHost '/q --hagemi-ai-worker-status' 87
        Run-Probe $outsideHost '--hagemi-ai-worker-status=forged' 87
    }else{Run-Probe $outsideHost '--untrusted-location' 0}
    Write-Host 'Exact filename outside product root denied PASS'

    New-OwnedDirectory $root $true
    $msiX64=Join-Path $root 'x64'
    $active=Join-Path $root 'active'
    $legacyX64=Join-Path $active 'x64'
    New-OwnedDirectory $msiX64 $false
    New-OwnedDirectory $active $false
    New-OwnedDirectory $legacyX64 $false
    foreach($layout in @($msiX64,$legacyX64)){
        $hostPath=Join-Path $layout 'WeaselServer.exe'
        $workerPath=Join-Path $layout 'hagemi_worker.exe'
        Copy-OwnedFile $hostExe $hostPath $hostHash
        Copy-OwnedFile $workerExe $workerPath $workerHash
        Copy-NativeDependencies $layout
        # Same production binary but no inherited controller handle; reject
        # before any application command or access to settings/credentials.
        Run-Probe $workerPath '--native-worker-channel x 1' 3
        if($ActualNativeServer){
            Run-Probe $hostPath '"--HAGEMI-AI-WORKER-STATUS"' 0
            Run-Probe $hostPath '--hagemi-ai-worker-status /q' 87
        }else{Run-Probe $hostPath '--protected-test' 0}
        # A fixed filename alone cannot authorize a user-writable image.
        # Introduce only an ACL fault on the owned disposable fixture, then
        # restore the exact previous ACL before further tests or cleanup.
        $before=Get-Acl -LiteralPath $workerPath
        $fault=Get-Acl -LiteralPath $workerPath
        $fault.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($user.SID,
            [Security.AccessControl.FileSystemRights]::Modify,[Security.AccessControl.AccessControlType]::Allow))
        Set-Acl -LiteralPath $workerPath -AclObject $fault
        try{
            if($ActualNativeServer){Run-Probe $hostPath '--hagemi-ai-worker-status' 5}
            else{Run-Probe $hostPath '--untrusted-location' 0}
        }finally{Set-Acl -LiteralPath $workerPath -AclObject $before}
        if($ActualNativeServer){
            Run-Probe $hostPath '--hagemi-ai-worker-status' 0
            Run-Probe $hostPath '--hagemi-ai-worker-status' 0
            Write-Host "Actual WeaselServer production status/revoke/stop and repeat, malformed arguments, writable-image denial PASS: $layout"
        }else{
            Run-Probe $hostPath '--protected-test' 0
            Run-Probe $hostPath '--abandon-child' 0
            Run-Probe $hostPath '--protected-test' 0
            Write-Host "Actual protected launch/role, writable-image denial, production OFF protocol, revoke/stop/relaunch and abrupt host contained cleanup PASS: $layout"
            Write-Host "Actual protected read-only settings intent missing/disabled/requested/hardlink/malformed, held rename/ancestor junction with reachable fixture, byte preservation, OFF and fixture cleanup PASS: $layout"
            Write-Host "Actual protected backend explicit intent refresh, supersession, expiry with heartbeat, revoke and shutdown PASS: $layout"
        }
    }
    if($ActualNativeServer){
        $data=Join-Path $msiX64 'data'
        New-OwnedDirectory $data $false
        $weaselConfig=Join-Path $nativeOutput 'data/weasel.yaml'
        Copy-OwnedFile $weaselConfig (Join-Path $data 'weasel.yaml') (Get-FileHash -LiteralPath $weaselConfig -Algorithm SHA256).Hash
        # Only synthetic offline Rime resources, no production dictionary.
        $fixtureData=@{
            'default.yaml'=@'
config_version: '1'
schema_list:
  - schema: hagemi_smoke
menu:
  page_size: 5
'@
            'hagemi_smoke.schema.yaml'=@'
schema:
  schema_id: hagemi_smoke
  name: Hagemi synthetic acceptance
  version: "1"
switches:
  - name: ascii_mode
    reset: 0
    states: [ Chinese, ASCII ]
engine:
  processors: [ ascii_composer, recognizer, key_binder, speller, selector, navigator, express_editor ]
  segmentors: [ ascii_segmentor, abc_segmentor, fallback_segmentor ]
  translators: [ table_translator ]
speller:
  alphabet: abcdefghijklmnopqrstuvwxyz
translator:
  dictionary: hagemi_smoke
  enable_user_dict: false
  enable_sentence: false
'@
            'hagemi_smoke.dict.yaml'=@'
---
name: hagemi_smoke
version: "1"
sort: original
...
synthetic	ni	100
'@
        }
        foreach($key in $fixtureData.Keys){
            $path=Join-Path $data $key
            if(Test-Path -LiteralPath $path){throw 'Lifecycle fixture data collision'}
            [IO.File]::WriteAllText($path,$fixtureData[$key]+"`n",[Text.UTF8Encoding]::new($false))
            $hash=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
            $ownedFiles.Add(@{Path=$path;Hash=$hash})
            $acl=Get-Acl -LiteralPath $path;$acl.SetOwner($admin);Set-Acl -LiteralPath $path -AclObject $acl
        }
        $childSource=Join-Path $PSScriptRoot 'test_product_worker_lifecycle_child.ps1'
        $childScript=Join-Path $outside 'test_product_worker_lifecycle_child.ps1'
        Copy-OwnedFile $childSource $childScript (Get-FileHash -LiteralPath $childSource -Algorithm SHA256).Hash
        $ps=Join-Path ([Environment]::SystemDirectory) 'WindowsPowerShell/v1.0/powershell.exe'
        $command='"'+$ps+'" -NoLogo -NoProfile -NonInteractive -File "'+$childScript+'" -FixtureSid '+$user.SID.Value
        $lifecycleStarted=$true
        $childStarted=$true
        $rc=[HagemiStandardLaunch]::RunContained($name,$env:COMPUTERNAME,$pw,$ps,$command,$outside,$user.SID.Value)
        if($rc -ne 0 -or -not [HagemiStandardLaunch]::ChildStopped){throw "Actual normal server lifecycle failed stage $rc"}
        Write-Host 'Actual protected normal server lifecycle: missing/OFF, ON same Worker beyond idle, toggle and invalid revoke/stop, rearm, duplicate and normal quit PASS'
        # Ordinary service must remain alive even if its exact Worker image is
        # no longer eligible. Change only this disposable fixture ACL.
        $workerPath=Join-Path $msiX64 'hagemi_worker.exe'
        $before=Get-Acl -LiteralPath $workerPath
        $fault=Get-Acl -LiteralPath $workerPath
        $fault.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($user.SID,
            [Security.AccessControl.FileSystemRights]::Modify,[Security.AccessControl.AccessControlType]::Allow))
        Set-Acl -LiteralPath $workerPath -AclObject $fault
        try{
            $rc=[HagemiStandardLaunch]::RunContained($name,$env:COMPUTERNAME,$pw,$ps,($command+' -Refused'),$outside,$user.SID.Value)
            if($rc -ne 0 -or -not [HagemiStandardLaunch]::ChildStopped){throw "Actual normal server Worker refusal failed stage $rc"}
        }finally{Set-Acl -LiteralPath $workerPath -AclObject $before}
        Write-Host 'Actual normal server remains alive and exits normally with untrusted Worker ACL PASS'
    }
}finally{
    if($childStarted -and -not [HagemiStandardLaunch]::ChildStopped){throw 'Owned child not confirmed stopped; preserve fixture'}
    $errors=@()
    if($null -ne $pw){$pw.Dispose()}
    if($null -ne $user){
        try{
            $sid=$user.SID.Value
            for($i=0;$i -lt 20;$i++){
                $profiles=@(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$sid'")
                if(-not @($profiles | Where-Object {$_.Loaded}).Count){break}
                Start-Sleep -Milliseconds 500
            }
            foreach($profile in $profiles){
                if($profile.SID -cne $sid -or $profile.Special -or $profile.Loaded){throw 'Owned fixture profile not safe to remove'}
                if($ActualNativeServer -and -not $lifecycleStarted){
                    # The early backend diagnostic must not initialize Rime or
                    # leave an application settings/profile directory.
                    foreach($relative in @('AppData/Roaming/HagemiIME','AppData/Local/HagemiIME','AppData/Roaming/Rime')){
                        if(Test-Path -LiteralPath (Join-Path $profile.LocalPath $relative)){
                            throw 'Native worker status unexpectedly initialized a product or original profile; preserve fixture'
                        }
                    }
                }
                Remove-CimInstance -InputObject $profile
            }
            if(@(Get-CimInstance -ClassName Win32_UserProfile -Filter "SID = '$sid'").Count){throw 'Fixture profile still exists'}
        }catch{$errors+=($_.Exception.Message)}
        try{Remove-LocalUser -SID $user.SID}catch{$errors+=($_.Exception.Message)}
    }
    # Remove known files only on an exact digest match; directories only if
    # empty and non-linked. Never recurse or repair an unexpected root.
    foreach($file in $ownedFiles){
        try{
            $item=Get-Item -LiteralPath $file.Path -Force
            if($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
               (Get-FileHash -LiteralPath $file.Path -Algorithm SHA256).Hash -cne $file.Hash){throw 'Fixture file drift; preserve'}
            Remove-Item -LiteralPath $file.Path -Force
        }catch{$errors+=($_.Exception.Message)}
    }
    for($i=$ownedDirs.Count-1;$i -ge 0;$i--){
        try{
            $path=$ownedDirs[$i]
            $item=Get-Item -LiteralPath $path -Force
            if(-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
               @(Get-ChildItem -LiteralPath $path -Force).Count){throw 'Fixture directory drift; preserve'}
            Remove-Item -LiteralPath $path -Force
        }catch{$errors+=($_.Exception.Message)}
    }
    if($errors.Count){throw ('Hosted fixture cleanup failure: '+($errors -join '; '))}
}
if($ActualNativeServer){
    Write-Host 'Actual standard account/protected fixture cleanup PASS; no product installer, real user input or provider calls'
}else{
    Write-Host 'Actual standard account/protected fixture cleanup PASS; synthetic settings intent only, no product installer, real IME or provider calls'
}
