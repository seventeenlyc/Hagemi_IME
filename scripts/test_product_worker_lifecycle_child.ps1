# Runs only as the disposable account from test_product_worker_hosted.ps1.
param([Parameter(Mandatory=$true)][string]$FixtureSid,[switch]$Refused)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$identity=[Security.Principal.WindowsIdentity]::GetCurrent()
try{
    if($identity.User.Value -cne $FixtureSid -or
       $env:USERNAME -cnotmatch '^hmg[0-9a-f]{12}$' -or
       ([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){
        throw 'Disposable standard-account identity required'
    }
}finally{$identity.Dispose()}
$fixtureParent=Split-Path -Parent $PSScriptRoot
if($fixtureParent -ine [Environment]::GetFolderPath('CommonApplicationData') -or
   (Split-Path -Leaf $PSScriptRoot) -cnotmatch '^HagemiWorkerProbe-[0-9a-f]{32}$'){
    throw 'Disposable protected fixture path required'
}

$layout=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HagemiIME\x64'
$serverPath=Join-Path $layout 'WeaselServer.exe'
$workerPath=Join-Path $layout 'hagemi_worker.exe'
$settings=Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'HagemiIME\settings'
$profile=Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'HagemiIME\Rime'
$original=Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'Rime'
$config=Join-Path $settings 'settings.cfg'
$server=$null
$stage=10
function Set-Intent([bool]$enabled){
    $value=$enabled.ToString().ToLowerInvariant()
    # Synthetic exact schema, no cloud/model/credentials requested.
    $bytes="schema_version=1`nai_features_enabled=$value`ncloud_calls_enabled=false`ninclude_context=false`nvoice_input_enabled=false`nlive_companion_enabled=false`nscreen_capture_enabled=false`ndoc_capture_enabled=false`nprovider=mock_local`nmodel=`nmax_context_chars=0`n"
    $temp=Join-Path $settings 'fixture.tmp'
    [IO.File]::WriteAllText($temp,$bytes,[Text.UTF8Encoding]::new($false))
    if(Test-Path -LiteralPath $config){
        $backup=Join-Path $settings 'fixture.previous'
        if(Test-Path -LiteralPath $backup){throw 'Unexpected synthetic backup collision'}
        [IO.File]::Replace($temp,$config,$backup)
        Remove-Item -LiteralPath $backup -Force
    }
    else{[IO.File]::Move($temp,$config)}
}
function Children {
    $server.Refresh()
    if($server.HasExited){throw "Normal server unexpectedly exited $($server.ExitCode)"}
    $items=@(Get-CimInstance -ClassName Win32_Process -Filter "ParentProcessId = $($server.Id) AND Name = 'hagemi_worker.exe'")
    foreach($item in $items){
        $exact=[Diagnostics.Process]::GetProcessById([int]$item.ProcessId)
        try{
            if($exact.MainModule.FileName -ine $workerPath -or $exact.SessionId -ne $server.SessionId){
                throw 'Unexpected worker identity'
            }
        }finally{$exact.Dispose()}
    }
    return $items
}
function Assert-NoWorker([int]$milliseconds){
    $until=[DateTime]::UtcNow.AddMilliseconds($milliseconds)
    do{
        if(@(Children).Count){throw 'Unexpected worker while disabled/refused'}
        Start-Sleep -Milliseconds 150
    }while([DateTime]::UtcNow -lt $until)
}
function Wait-Worker {
    $until=[DateTime]::UtcNow.AddSeconds(20)
    do{
        $items=@(Children)
        if($items.Count -gt 1){throw 'Multiple workers'}
        if($items.Count -eq 1){
            $p=[Diagnostics.Process]::GetProcessById([int]$items[0].ProcessId)
            [void]$p.Handle
            return $p
        }
        Start-Sleep -Milliseconds 150
    }while([DateTime]::UtcNow -lt $until)
    throw 'No actual ordinary server worker'
}
function Wait-CleanExit($p){
    if(-not $p.WaitForExit(12000) -or $p.ExitCode -ne 0){throw 'Worker did not exit cleanly'}
}
try{
    if(Test-Path -LiteralPath $original){throw 'Unexpected original Rime profile'}
    if(-not $Refused){
        # Previous diagnostic invocations must not create these trees.
        if((Test-Path -LiteralPath (Split-Path -Parent $settings)) -or
           (Test-Path -LiteralPath (Split-Path -Parent $profile))){throw 'Probe initialized profile'}
        New-Item -ItemType Directory -Path $profile,$settings -Force | Out-Null
    }
    # No synthetic-server environment or command-line option on this path.
    foreach($key in @('HAGEMI_SYNTHETIC_E2E','HAGEMI_LOCAL_MOCK_PREVIEW','HAGEMI_NATIVE_ASSOCIATION_HOST')){
        Remove-Item -LiteralPath "Env:$key" -ErrorAction SilentlyContinue
    }
    if($Refused){
        if(-not (Test-Path -LiteralPath $config -PathType Leaf)){throw 'Previous fixture settings missing'}
        Set-Intent $true
    }
    $stage=11
    $server=Start-Process -FilePath $serverPath -WorkingDirectory $layout -PassThru
    Assert-NoWorker 3000
    if(-not $Refused){
        $stage=12
        Set-Intent $false
        Assert-NoWorker 1500
        $stage=13
        Set-Intent $true
        $child=Wait-Worker
        try{
            # Verify same genuine child beyond the Worker's five-second
            # idle limit, which requires actual authenticated OFF exchanges.
            $until=[DateTime]::UtcNow.AddSeconds(6)
            do{
                $items=@(Children)
                if($items.Count -ne 1 -or $items[0].ProcessId -ne $child.Id){throw 'Worker not sustained'}
                Start-Sleep -Milliseconds 250
            }while([DateTime]::UtcNow -lt $until)
            $stage=14
            Set-Intent $false
            Wait-CleanExit $child
            Assert-NoWorker 1000
        }finally{$child.Dispose()}
        $stage=15
        Set-Intent $true
        $child=Wait-Worker
        try{
            # Invalid file forces a clean stop without a restart storm.
            [IO.File]::WriteAllText($config,'invalid',[Text.UTF8Encoding]::new($false))
            Wait-CleanExit $child
            Assert-NoWorker 1000
        }finally{$child.Dispose()}
        $stage=16
        Set-Intent $true
        Assert-NoWorker 1500
        Set-Intent $false
        Assert-NoWorker 1500
        Set-Intent $true
        $child=Wait-Worker
    }
    $stage=17
    # A second ordinary server may not become another controller.
    $second=Start-Process -FilePath $serverPath -WorkingDirectory $layout -PassThru
    try{
        if(-not $second.WaitForExit(10000) -or $second.ExitCode -ne -1){throw 'Second service did not refuse with expected exit -1'}
    }finally{$second.Dispose()}
    if(-not $Refused){
        $items=@(Children)
        if($items.Count -ne 1 -or $items[0].ProcessId -ne $child.Id){throw 'Second instance disturbed exact worker'}
    }else{Assert-NoWorker 1500}
    # RunContained returns only the child process exit code to the outer
    # harness. Keep the shutdown assertions, but distinguish each failure.
    $stage=181
    $before=(Get-FileHash -LiteralPath $config -Algorithm SHA256).Hash
    $stage=182
    # Hold the CreateProcess-backed Process handle from launch, even if /q
    # exits before the test can wait. A missing exit code is not success.
    $quitInfo=[Diagnostics.ProcessStartInfo]::new()
    $quitInfo.FileName=$serverPath
    $quitInfo.WorkingDirectory=$layout
    $quitInfo.Arguments='/q'
    $quitInfo.UseShellExecute=$false
    $quit=[Diagnostics.Process]::Start($quitInfo)
    if($null -eq $quit){throw 'Quit process was not created'}
    try{
        $stage=183
        [void]$quit.Handle
        if(-not $quit.WaitForExit(10000)){throw 'Normal quit command timed out'}
        $stage=184
        $exitCode=$quit.ExitCode
        if($null -eq $exitCode){$stage=184998;throw 'Quit exit code unavailable'}
        if($exitCode -ne 0){
            # Preserve small Win32 exit codes (e.g. 184170=ERROR_BUSY)
            # and negative native status codes verbatim in RunContained.
            if($exitCode -lt 0){$stage=$exitCode}
            elseif($exitCode -lt 998){$stage=184000+$exitCode}
            else{$stage=184999}
            throw "Normal quit command exit $exitCode"
        }
    }finally{$quit.Dispose()}
    $stage=185
    if(-not $server.WaitForExit(15000)){throw 'Normal server failed to stop'}
    $stage=186
    if($server.ExitCode -ne 0){
        if($server.ExitCode -eq -1){$stage=186001}
        throw "Normal server exit $($server.ExitCode)"
    }
    if(-not $Refused){
        $stage=187
        try{
            if(-not $child.WaitForExit(12000)){throw 'Worker did not stop after server'}
            $stage=188
            if($child.ExitCode -ne 0){throw "Worker exit $($child.ExitCode)"}
        }finally{$child.Dispose()}
    }
    $stage=189
    if((Get-FileHash -LiteralPath $config -Algorithm SHA256).Hash -cne $before -or
       (Test-Path -LiteralPath $original)){throw 'Production read-only boundary changed'}
    exit 0
}catch{
    Write-Error -ErrorAction Continue "Lifecycle stage ${stage}: $($_.Exception.Message)"
    exit $stage
}finally{
    if($null -ne $server){
        # Exact fixture process; outer contained test job drains descendants.
        $server.Refresh()
        if(-not $server.HasExited){$server.Kill();$server.WaitForExit()}
        $server.Dispose()
    }
}
