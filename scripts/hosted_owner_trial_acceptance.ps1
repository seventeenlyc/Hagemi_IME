# Explicit disposable hosted acceptance only. No distribution here.
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted' -or
   $env:RUNNER_OS -ne 'Windows' -or $env:GITHUB_REPOSITORY -ne 'seventeenlyc/Hagemi_IME'){
  throw 'Owner trial test requires the disposable hosted project runner'
}
$ErrorActionPreference = 'Stop'
. ./scripts/owner_trial_gate.ps1
& ./scripts/test_owner_trial_gate.ps1
$stage = Join-Path $env:RUNNER_TEMP 'hagemi-047-staging'
$prepared = Join-Path $env:RUNNER_TEMP 'hagemi-060-prepared'
$resources = Join-Path $env:RUNNER_TEMP 'hagemi-060-resources'
$build = Join-Path $env:RUNNER_TEMP 'hagemi-060-build'
python scripts/build_real_nsis_payload.py prepare $stage $prepared
if ($LASTEXITCODE -ne 0) { throw 'Registration layout preparation failed' }
python scripts/generate_embedded_setup.py --verified-payload (Join-Path $prepared 'payload') --output $resources
if ($LASTEXITCODE -ne 0) { throw 'Setup resource generation failed' }
cmake -S native/trial_setup -B $build -A x64 -DHAGEMI_TRIAL_HOSTED_TEST=ON "-DHAGEMI_EMBEDDED_RESOURCE_DIR=$($resources.Replace('\','/'))"
if ($LASTEXITCODE -ne 0) { throw 'Hosted setup configure failed' }
cmake --build $build --config Release --parallel 2
if ($LASTEXITCODE -ne 0) { throw 'Hosted setup build failed' }
$runtimeBuild = Join-Path $env:RUNNER_TEMP 'hagemi-060-runtime'
cmake -S native/hosted_offline -B $runtimeBuild -A x64 -DHAGEMI_HOSTED_OFFLINE_TEST=ON
if ($LASTEXITCODE -ne 0) { throw 'Hosted runtime configure failed' }
cmake --build $runtimeBuild --config Release --parallel 2
if ($LASTEXITCODE -ne 0) { throw 'Hosted runtime build failed' }
$bootstrapBuild = Join-Path $env:RUNNER_TEMP 'hagemi-060-bootstrap'
cmake -S native/trial_bootstrap -B $bootstrapBuild -A x64 -DHAGEMI_TRIAL_HOSTED_TEST=ON -DHAGEMI_OWNER_TRIAL_BUILD=ON "-DHAGEMI_EMBEDDED_RESOURCE_DIR=$($resources.Replace([char]92,[char]47))"
if ($LASTEXITCODE -ne 0) { throw 'Hosted bootstrap configure failed' }
cmake --build $bootstrapBuild --config Release --parallel 2
if ($LASTEXITCODE -ne 0) { throw 'Hosted bootstrap build failed' }
$setup = Join-Path $bootstrapBuild 'Release/HagemiIME-HostedBootstrap.exe'
$verifier = Join-Path $build 'Release/HagemiIME-HostedTrial-Candidate.exe'
$runner = Join-Path $runtimeBuild 'Release/HagemiHostedLimitedRunner.exe'
$ordinaryCandidate = Join-Path $runtimeBuild 'Release/HagemiIME-HostedTrial-Candidate.exe'
$bootstrapCopy = Join-Path $runtimeBuild 'Release/HagemiIME-HostedBootstrap.exe'
Copy-Item -LiteralPath $verifier -Destination $ordinaryCandidate
Copy-Item -LiteralPath $setup -Destination $bootstrapCopy
if((Get-FileHash -LiteralPath $verifier -Algorithm SHA256).Hash -cne (Get-FileHash -LiteralPath $ordinaryCandidate -Algorithm SHA256).Hash){throw 'Verifier copy SHA-256 mismatch'}
$testedDigest=(Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant()
Assert-OwnerTrialBinaryBinding $setup $bootstrapCopy $testedDigest
$digestFile=Join-Path $env:RUNNER_TEMP 'hagemi-060-accepted-binary.sha256'
$digestStream=[IO.File]::Open($digestFile,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
try{
  $digestBytes=[Text.Encoding]::ASCII.GetBytes($testedDigest)
  $digestStream.Write($digestBytes,0,$digestBytes.Length)
}finally{$digestStream.Dispose()}
Write-Output 'Exact bootstrap and verifier copies SHA-256 matched; pre-acceptance digest bound'
$sdk = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10/bin'
$mt = @(Get-ChildItem -LiteralPath $sdk -Filter 'mt.exe' -File -Recurse | Where-Object {$_.Directory.Name -eq 'x64'} | Sort-Object FullName -Descending | Select-Object -First 1)
if($mt.Count -ne 1){throw 'Windows SDK manifest tool unavailable'}
foreach($pair in @(@($setup,'requireAdministrator','bootstrap'),@($verifier,'asInvoker','verifier'))){
  $manifestOut = Join-Path $env:RUNNER_TEMP ("hagemi-060-"+$pair[2]+".manifest")
  & $mt[0].FullName "-inputresource:$($pair[0]);#1" "-out:$manifestOut"
  if($LASTEXITCODE -ne 0){throw 'Embedded PE manifest extraction failed'}
  [xml]$xml = Get-Content -LiteralPath $manifestOut -Raw
  $levels = @($xml.GetElementsByTagName('requestedExecutionLevel'))
  if($levels.Count -ne 1 -or $levels[0].GetAttribute('level') -cne $pair[1] -or $levels[0].GetAttribute('uiAccess') -cne 'false'){throw 'Embedded PE manifest authority mismatch'}
  Write-Output ("Actual embedded PE manifest "+$pair[2]+" "+$pair[1]+" uiAccess=false PASS")
}
function Invoke-Owned([string]$exe,[string[]]$arguments,[int]$seconds,[int]$expected=0) {
  $start = [Diagnostics.ProcessStartInfo]::new()
  $start.FileName = $exe
  $start.UseShellExecute = $false
  $start.WorkingDirectory = Split-Path $exe
  # Explicitly exercise the owner-trial binary without CI identity
  # signals. The separate asInvoker verifier stays hosted-only.
  if([IO.Path]::GetFileName($exe) -ceq 'HagemiIME-HostedBootstrap.exe'){
    foreach($key in @('GITHUB_ACTIONS','RUNNER_ENVIRONMENT','RUNNER_OS','GITHUB_REPOSITORY')){
      [void]$start.Environment.Remove($key)
    }
  }
  foreach($arg in $arguments){[void]$start.ArgumentList.Add($arg)}
  $process = [Diagnostics.Process]::Start($start)
  try {
    if(-not $process.WaitForExit($seconds*1000)){
      $process.Kill(); $process.WaitForExit(); throw "Owned executable timed out: $exe"
    }
    if($process.ExitCode -ne $expected){throw "Owned executable $exe failed: exit $($process.ExitCode), expected $expected"}
  } finally {$process.Dispose()}
}
$product = Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)) 'HagemiIME'
$journal = Join-Path $product 'journal.v1'
$runtimeReady=Join-Path $product 'runtime-ready.v1'
$clsid = '{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
$com = "Software\Classes\CLSID\$clsid"
$tip = "Software\Microsoft\CTF\TIP\$clsid"
function Assert-ProductRegistrationAbsent {
  foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
    foreach($hive in @([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryHive]::CurrentUser)){
      $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey($hive,$view)
      try {
        foreach($path in @($com,$tip)){
          $existing=$key.OpenSubKey($path)
          if($existing){$existing.Dispose();throw 'Existing product registration refused'}
        }
      } finally {$key.Dispose()}
    }
  }
}
Assert-ProductRegistrationAbsent
Invoke-Owned $runner @('--preflight') 30
# Simulated original Weasel data, never touch a preexisting path.
# Dedicated disposable hosted machine; marker is created once.
$originalUser = Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ApplicationData)) 'Rime'
$originalProgram = Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)) 'Rime'
foreach($root in @($originalUser,$originalProgram)){
  if(Test-Path -LiteralPath $root){throw 'Existing original product path refused for isolated fixture'}
}
[void](New-Item -ItemType Directory -Path $originalUser -ErrorAction Stop)
[void](New-Item -ItemType Directory -Path $originalProgram -ErrorAction Stop)
$originalMarkers = @((Join-Path $originalUser 'hagemi-original-sentinel.bin'),(Join-Path $originalProgram 'hagemi-original-sentinel.bin'))
$originalHashes = @{}
foreach($marker in $originalMarkers){
  $stream = [IO.File]::Open($marker,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
  try{
    $bytes=[Text.Encoding]::UTF8.GetBytes("original-weasel-fixture-"+[Guid]::NewGuid().ToString('N'))
    $stream.Write($bytes,0,$bytes.Length)
  }finally{$stream.Dispose()}
  $originalHashes[$marker]=(Get-FileHash -LiteralPath $marker -Algorithm SHA256).Hash
}
$ownedJournal = $null
$lockedLog = $null
$lockedPath = $null
$sawLockedFailure = $false
$removed = $false
try {
  Invoke-Owned $setup @('--verify-payload') 60
  Invoke-Owned $verifier @('--verify-running') 30 3
  Invoke-Owned $setup @('--verify-running') 30 2
  Invoke-Owned $setup @('--install','C:/arbitrary') 30 2
  # Actually dispatch Cancel and Install through the owned no-arg
  # GUI, under an already elevated hosted token (not UAC itself).
  & ./scripts/test_owner_trial_ui.ps1 -Setup $setup -Choice Cancel
  Invoke-Owned $runner @('--preflight') 30
  Assert-ProductRegistrationAbsent
  Write-Output 'GUI Cancel left both HKLM/HKCU registry views absent PASS'
  & ./scripts/test_owner_trial_ui.ps1 -Setup $setup -Choice Install
  $record=Get-Content -LiteralPath $journal
  if($record.Count -ne 8 -or $record[1] -cne 'i' -or $record[2] -cne 'f' -or $record[3] -cne 'c' -or
     $record[5] -cnotmatch '^[0-9a-f]{32}$' -or $record[6] -cne '-' -or
     $record[7] -cne '22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257'){
    throw 'Fresh installed journal unproven'
  }
  $ownedJournal=(Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash
  $readyBytes="HAGEMI-RUNTIME-READY-1`n"+$record[7]+"`n"
  if([IO.File]::ReadAllText($runtimeReady,[Text.Encoding]::ASCII) -cne $readyBytes){throw 'Committed marker does not bind installed generation'}
  $readyHash=(Get-FileHash -LiteralPath $runtimeReady -Algorithm SHA256).Hash
  # Actual direct privileged uninstall before runtime starts must fail while
  # a read-only process holds the readiness file without delete sharing.
  $reader=[IO.File]::Open($runtimeReady,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
  try{
    Invoke-Owned $setup @('--uninstall') 180 4
    if((Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash -cne $ownedJournal -or
       (Get-FileHash -LiteralPath $runtimeReady -Algorithm SHA256).Hash -cne $readyHash){
      throw 'Busy readiness invalidation changed journal or marker'
    }
  }finally{$reader.Dispose()}
  Write-Output 'Actual installed readiness digest and held-reader refusal before journal rollover PASS'

  # Same-image fixed install is verification, not repair. Preserve
  # the fresh journal so finally can remove this owned state.
  Invoke-Owned $setup @('--install') 180
  if((Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash -cne $ownedJournal){throw 'Repeated install changed committed journal'}
  if((Get-FileHash -LiteralPath $runtimeReady -Algorithm SHA256).Hash -cne $readyHash){throw 'Repeated install changed committed readiness bytes'}
  Write-Output 'GUI install then same-image CLI verification preserved journal PASS' 
  Invoke-Owned $runner @('--bootstrap') 340
  # Owned test diagnostic is exclusively held to exercise a real
  # read failure during finally without touching any existing log.
  $lockedPath = Join-Path (Join-Path $env:TEMP 'hagemi.ime') ("hagemi.ime-fixture-"+[Guid]::NewGuid().ToString('N')+".log")
  $lockedLog = [IO.File]::Open($lockedPath,[IO.FileMode]::CreateNew,[IO.FileAccess]::ReadWrite,[IO.FileShare]::None)
} finally {
  try {
    try {
      $logDir = Join-Path $env:TEMP 'hagemi.ime'
      if(Test-Path -LiteralPath $logDir){
        foreach($log in @(Get-ChildItem -LiteralPath $logDir -File | Where-Object {$_.Name -like 'hagemi.ime*' -and $_.Length -lt 4194304})){
          try{
            Write-Output ("Hosted product log: "+$log.Name)
            Get-Content -LiteralPath $log.FullName -Tail 45 -ErrorAction Stop
          }catch{
            if($lockedPath -and $log.Name -ceq [IO.Path]::GetFileName($lockedPath)){$sawLockedFailure=$true;Write-Output 'Exact owned locked diagnostic read refused'}
            Write-Warning 'Hosted diagnostic read unavailable; proceeding with owned teardown'
          }
        }
      }
    }catch{
      Write-Warning 'Hosted diagnostic enumeration unavailable; proceeding with owned teardown'
    }
  }finally{
    try{
      if($ownedJournal){
        if((Get-FileHash -LiteralPath $journal -Algorithm SHA256).Hash -cne $ownedJournal){throw 'Owned fresh journal changed; refusing teardown'}
        Invoke-Owned $setup @('--uninstall') 180
        if(Test-Path -LiteralPath $runtimeReady){throw 'Readiness marker survives removal'}
        foreach($leaf in @('active','parked','staged','.incoming-copy')){
          if(Test-Path -LiteralPath (Join-Path $product $leaf)){throw "Owned generation remains after removal: $leaf"}
        }
        foreach($view in @([Microsoft.Win32.RegistryView]::Registry64,[Microsoft.Win32.RegistryView]::Registry32)){
          foreach($hive in @([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryHive]::CurrentUser)){
            $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey($hive,$view)
            try {
              foreach($path in @($com,$tip)){
                $existing=$key.OpenSubKey($path)
                if($existing){$existing.Dispose();throw 'Registration remains after owned uninstall'}
              }
            } finally {$key.Dispose()}
          }
        }
        $removed=$true
      }
    }finally{
      if($lockedLog){$lockedLog.Dispose();Remove-Item -LiteralPath $lockedPath}
    }
  }
}
if(-not $sawLockedFailure -or -not $removed){throw 'Locked diagnostic refusal did not prove teardown'}
$userMarker = Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::ApplicationData)) 'HagemiIME/Rime/hosted-fixture.txt'
if((Get-Content -LiteralPath $userMarker -Raw) -cne 'owned-hosted-fixture'){throw 'User data sentinel changed'}
Write-Output 'Dual-view registry and generation absence plus existing user sentinel preserved PASS' 
foreach($marker in $originalMarkers){
  if((Get-FileHash -LiteralPath $marker -Algorithm SHA256).Hash -cne $originalHashes[$marker]){throw 'Original Weasel fixture contents changed'}
}
Write-Output 'Original simulated Weasel program and user-data sentinel hashes unchanged PASS' 
Write-Output 'Actual exclusive diagnostic read failure did not skip owned uninstall PASS'
Write-Output 'Installed ordinary-user runtime actual offline TSF path succeeded and setup removed product'

if([IO.File]::ReadAllText($digestFile,[Text.Encoding]::ASCII) -cne $testedDigest){throw 'Recorded digest changed during acceptance'}
Assert-OwnerTrialBinaryBinding $setup $bootstrapCopy $testedDigest
Write-Output 'Actual tested owner trial binary bound to independent pre-acceptance SHA-256 PASS'
