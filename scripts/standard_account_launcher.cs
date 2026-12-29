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
