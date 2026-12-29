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
    Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Security;
using System.Security.Principal;
using System.Runtime.InteropServices;
using System.ComponentModel;
using System.IO;
using Microsoft.Win32.SafeHandles;
public static class HagemiStandardLaunch {
 [StructLayout(LayoutKind.Sequential)] struct StartupInfo {
   public int cb; public IntPtr reserved,desktop,title;
   public uint x,y,xSize,ySize,xChars,yChars,fill,flags;
   public ushort show,reserved2Size; public IntPtr reserved2,stdin,stdout,stderr;
 }
 [StructLayout(LayoutKind.Sequential)] struct ProcessInfo {
   public IntPtr process,thread; public uint processId,threadId;
 }
 [DllImport("advapi32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
 [return:MarshalAs(UnmanagedType.Bool)]
 static extern bool CreateProcessWithLogonW(string user,string domain,IntPtr password,uint logonFlags,string app,StringBuilder args,
     uint creationFlags,IntPtr env,string cwd,ref StartupInfo startup,out ProcessInfo info);
 [DllImport("advapi32.dll",SetLastError=true)] static extern bool OpenProcessToken(IntPtr process,uint access,out IntPtr token);
 [DllImport("advapi32.dll",SetLastError=true)] static extern bool GetTokenInformation(IntPtr token,int kind,IntPtr value,int size,out int needed);
 [DllImport("kernel32.dll",SetLastError=true)] static extern uint ResumeThread(IntPtr thread);
 [DllImport("kernel32.dll",SetLastError=true)] static extern uint WaitForSingleObject(IntPtr process,uint milliseconds);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool GetExitCodeProcess(IntPtr process,out uint exitCode);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool TerminateProcess(IntPtr process,uint exitCode);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool CloseHandle(IntPtr handle);
 [StructLayout(LayoutKind.Sequential)] struct FileInfoNative {
   public uint attributes;
   public System.Runtime.InteropServices.ComTypes.FILETIME created,accessed,written;
   public uint volume,sizeHigh,sizeLow,links,indexHigh,indexLow;
 }
 [DllImport("kernel32.dll",CharSet=CharSet.Unicode,ExactSpelling=true,SetLastError=true)]
 static extern SafeFileHandle CreateFileW(string path,uint access,uint share,IntPtr security,uint disposition,uint flags,IntPtr template);
 [DllImport("kernel32.dll",SetLastError=true)] static extern uint GetFileType(SafeFileHandle handle);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool GetFileInformationByHandle(SafeFileHandle handle,out FileInfoNative info);
 static SafeFileHandle OpenEvidence(string path) {
   // Open the leaf itself, deny write/delete sharing, and validate on this
   // same handle before any read of the standard-user-owned output.
   SafeFileHandle h=CreateFileW(path,0x80000000,1,IntPtr.Zero,3,0x00200000,IntPtr.Zero);
   if(h.IsInvalid){h.Dispose();throw new Win32Exception(Marshal.GetLastWin32Error(),"Open evidence");}
   try {
     FileInfoNative info;
     if(GetFileType(h)!=1 || !GetFileInformationByHandle(h,out info))
       throw new InvalidDataException("Evidence is not a regular disk file");
     ulong length=((ulong)info.sizeHigh<<32)|info.sizeLow;
     if((info.attributes & 0x410)!=0 || info.links!=1 || length>131072)
       throw new InvalidDataException("Evidence is not a private regular file");
     return h;
   }catch{h.Dispose();throw;}
 }
 public static void ValidateEvidenceFile(string path) {using(SafeFileHandle h=OpenEvidence(path)){}}
 public static string ReadEvidence(string path) {
   using(SafeFileHandle h=OpenEvidence(path))
   using(FileStream fs=new FileStream(h,FileAccess.Read))
   using(StreamReader reader=new StreamReader(fs,true)) {
     return reader.ReadToEnd();
   }
 }

 public static bool ChildStopped {get;private set;}
 static HagemiStandardLaunch() { ChildStopped=true; }
 // TokenUser and TokenGroups are read directly from the owned process token.
 // No account lookup, impersonation, elevation, or access-control changes.
 [StructLayout(LayoutKind.Sequential)] struct SidAndAttributes { public IntPtr sid; public uint attributes; }
 [StructLayout(LayoutKind.Sequential)] struct GroupsHeader {public uint count; public SidAndAttributes first;}
 static IntPtr Query(IntPtr token,int kind,out int size) {
   int n; GetTokenInformation(token,kind,IntPtr.Zero,0,out n);
   if(n<=0 || n>1048576)throw new InvalidOperationException("Invalid token-info size, kind="+kind);
   IntPtr p=Marshal.AllocHGlobal(n);
   try{
     if(!GetTokenInformation(token,kind,p,n,out size))throw new Win32Exception(Marshal.GetLastWin32Error(),"GetTokenInformation kind="+kind);
     if(size<=0 || size>n)throw new InvalidOperationException("Invalid returned token-info size");
     return p;
   }catch{Marshal.FreeHGlobal(p);throw;}
 }
 static string ReadSid(IntPtr p) {
   if(p==IntPtr.Zero)throw new InvalidOperationException("Missing token SID");
   return new SecurityIdentifier(p).Value;
 }
 static void VerifyToken(IntPtr process,string expectedSid) {
   IntPtr t;
   if(!OpenProcessToken(process,8,out t))throw new Win32Exception(Marshal.GetLastWin32Error(),"OpenProcessToken");
   try {
     int n;
     IntPtr p=Query(t,1,out n);
     try {
       if(n<Marshal.SizeOf(typeof(SidAndAttributes)) || ReadSid(Marshal.ReadIntPtr(p))!=expectedSid)
         throw new InvalidOperationException("Unexpected child user SID");
     }finally{Marshal.FreeHGlobal(p);}
     p=Query(t,2,out n);
     try {
       int offset=(int)Marshal.OffsetOf(typeof(GroupsHeader),"first");
       int stride=Marshal.SizeOf(typeof(SidAndAttributes));
       int count=Marshal.ReadInt32(p);
       if(n<offset || count<0 || count>(n-offset)/stride)throw new InvalidOperationException("Invalid group bounds");
       for(int i=0;i<count;i++) {
         if(ReadSid(Marshal.ReadIntPtr(p,offset+i*stride))=="S-1-5-32-544")
           throw new InvalidOperationException("Child Administrators group refused");
       }
     }finally{Marshal.FreeHGlobal(p);}
     p=Query(t,25,out n);
     try {
       if(n<Marshal.SizeOf(typeof(SidAndAttributes)) || ReadSid(Marshal.ReadIntPtr(p))!="S-1-16-8192")
         throw new InvalidOperationException("Expected actual Medium IL");
     }finally{Marshal.FreeHGlobal(p);}
     p=Query(t,20,out n);
     try{
       if(n<sizeof(int) || Marshal.ReadInt32(p)!=0)throw new InvalidOperationException("Elevated child token refused");
     }finally{Marshal.FreeHGlobal(p);}
   }finally{CloseHandle(t);}
 }
 public static uint Run(string user,string domain,SecureString password,string app,string args,string cwd,string sid) {
   ChildStopped=true;
   StartupInfo si=new StartupInfo();si.cb=Marshal.SizeOf(typeof(StartupInfo));
   ProcessInfo pi=new ProcessInfo();
   IntPtr secret=Marshal.SecureStringToGlobalAllocUnicode(password);
   try {
     // LOGON_WITH_PROFILE + suspended + no window. Null environment means
     // target-user profile environment, never inherit runner credentials.
     if(!CreateProcessWithLogonW(user,domain,secret,1,app,new StringBuilder(args),0x08000004,IntPtr.Zero,cwd,ref si,out pi))
       throw new Win32Exception(Marshal.GetLastWin32Error(),"CreateProcessWithLogonW");
     ChildStopped=false;
   }finally{Marshal.ZeroFreeGlobalAllocUnicode(secret);}
   try {
     Console.WriteLine("Created own suspended standard-account process.");
     try{VerifyToken(pi.process,sid);}
     catch(Exception e){throw new InvalidOperationException("Read-only child token verification failed: "+e.GetType().Name+": "+e.Message,e);}
     Console.WriteLine("Parent token readback: exact SID, no Administrators group, Medium IL and not elevated PASS");
     if(ResumeThread(pi.thread)==0xffffffff)throw new Win32Exception(Marshal.GetLastWin32Error());
     uint wait=WaitForSingleObject(pi.process,120000);
     if(wait!=0)throw new InvalidOperationException("Standard user child did not exit normally within deadline: "+wait);
     ChildStopped=true;
     uint exitCode;
     if(!GetExitCodeProcess(pi.process,out exitCode))throw new Win32Exception(Marshal.GetLastWin32Error());
     return exitCode;
   }finally {
     if(!ChildStopped) {
       TerminateProcess(pi.process,1);
       ChildStopped=WaitForSingleObject(pi.process,5000)==0;
     }
     CloseHandle(pi.thread);CloseHandle(pi.process);
   }
 }
}
'@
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
