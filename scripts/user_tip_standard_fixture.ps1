# Shared fixture functions are exact copies of the verified administrator probe.
$fixedTip='0804:{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
$apiTip='0x'+$fixedTip
function Get-Override {
    $value=Get-WinDefaultInputMethodOverride
    if ($null -eq $value) { return $null }
    return [string]$value.InputMethodTip
}
function Get-FullSnapshot {
    $items=@(
        foreach($entry in (Get-WinUserLanguageList)){
            $fields=[ordered]@{}
            foreach($prop in $entry.PSObject.Properties){
                if($prop.Name -ceq 'InputMethodTips'){ $fields[$prop.Name]=@($prop.Value) }
                else { $fields[$prop.Name]=$prop.Value }
            }
            [pscustomobject]$fields
        }
    )
    return [pscustomobject]@{DefaultTip=(Get-Override); Languages=$items}
}
function FullJson($value){ return ($value | ConvertTo-Json -Depth 12 -Compress) }
function EqualSnapshot($left,$right){return [string]::Equals((FullJson $left),(FullJson $right),[StringComparison]::Ordinal)}
function ContainsProduct($snap){
    foreach($entry in $snap.Languages){
        foreach($tip in $entry.InputMethodTips){
            if([string]::Equals($tip,$fixedTip,[StringComparison]::OrdinalIgnoreCase)){return $true}
        }
    }
    return $false
}
function Get-ProductRegistryState {
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    foreach($hive in @('LocalMachine','CurrentUser')){
        foreach($view in @('Registry64','Registry32')){
            $key=[Microsoft.Win32.RegistryKey]::OpenBaseKey(
               [Microsoft.Win32.RegistryHive]$hive,[Microsoft.Win32.RegistryView]$view)
            try {
                foreach($path in @("Software\Classes\CLSID\$clsid","Software\Microsoft\CTF\TIP\$clsid")){
                    $found=$key.OpenSubKey($path)
                    if($null -ne $found){
                        try { "$hive/$view/$path subkeys=$($found.GetSubKeyNames() -join ',') values=$($found.GetValueNames() -join ',')" }
                        finally {$found.Dispose()}
                    }
                }
            } finally {$key.Dispose()}
        }
    }
}
function Show-ProductState([string]$stage){
    $state=@(Get-ProductRegistryState)
    if($state.Count -eq 0){Write-Host "$stage : owned registration absent"}
    else{foreach($item in $state){Write-Host "$stage : $item"}}
}
function AssertProductAbsent {
    $state=@(Get-ProductRegistryState)
    if($state.Count -ne 0){throw ('Unexpected product registration: '+($state -join '; '))}
}
function Assert-RegisteredProduct([string]$view,[string]$dll){
    $clsid='{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}'
    $profile='{3B9B8B30-8275-5BD1-93E0-4137ED124492}'
    $machine=[Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine,[Microsoft.Win32.RegistryView]$view)
    try {
        $com=$machine.OpenSubKey("Software\Classes\CLSID\$clsid\InprocServer32")
        if($null -eq $com){throw "Missing product COM registration in $view"}
        try{
            if([string]$com.GetValue('ThreadingModel') -cne 'Apartment' -or
               -not [string]::Equals([IO.Path]::GetFullPath([string]$com.GetValue('')),[IO.Path]::GetFullPath($dll),[StringComparison]::OrdinalIgnoreCase)){
               throw "Unexpected product COM registration in $view"
            }
        }finally{$com.Dispose()}
        $tip=$machine.OpenSubKey("Software\Microsoft\CTF\TIP\$clsid\LanguageProfile\0x00000804\$profile")
        if($null -eq $tip){throw "Missing product language profile in $view"}
        $tip.Dispose()
    }finally{$machine.Dispose()}
}
function RunReg([string]$exe,[string]$dll,[bool]$remove){
    $argsList=if($remove){@('/u','/s',$dll)}else{@('/s',$dll)}
    $argLine=($argsList | ForEach-Object {'"'+[string]$_+'"'}) -join ' '
    $p=Start-Process -FilePath $exe -ArgumentList $argLine -PassThru
    try{
        if(-not $p.WaitForExit(30000)){ $p.Kill(); throw 'Fixture registration timeout' }
        if($p.ExitCode -ne 0){throw "Fixture registration exit $($p.ExitCode)"}
    } finally {$p.Dispose()}
}
