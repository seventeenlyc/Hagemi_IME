# Pure checks shared by the actual owner-only retention step and hosted tests.
function Test-OwnerTrialDispatch([string]$Repository,[string]$Ref,[string]$Event,
  [string]$Actor,[string]$ActorId,[string]$TriggeringActor,[string]$Approval) {
  return ($Repository -ceq 'seventeenlyc/Hagemi_IME' -and $Ref -ceq 'refs/heads/main' -and
    $Event -ceq 'workflow_dispatch' -and $Actor -ceq 'seventeenlyc' -and
    $ActorId -ceq '233707199' -and $TriggeringActor -ceq 'seventeenlyc' -and $Approval -ceq 'true')
}
function Assert-OwnerTrialBinaryBinding([string]$Setup,[string]$Copy,[string]$Expected) {
  if($Expected -cnotmatch '^[0-9a-f]{64}$'){throw 'Invalid recorded owner trial binary SHA-256'}
  foreach($path in @($Setup,$Copy)){
    $item=Get-Item -LiteralPath $path -ErrorAction Stop
    if($item.PSIsContainer -or $item.Length -le 0 -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
      (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() -cne $Expected){
      throw 'Owner trial binary no longer matches independently recorded pre-acceptance digest'
    }
  }
}
