#pragma once
// Hosted-only integration evidence. The test PS adapter is outside the payload,
// but it invokes the exact installed, held targeted TIP modules.
#include "seed_deploy.hpp"
#include "../HagemiProductIdentity.hpp"
namespace tip_server {
using seed_deploy::Handle;
namespace fs=std::filesystem;
inline std::optional<std::wstring> pipe_name(){
  wchar_t user[32768]{};DWORD size=32768,session=0;
  if(!GetUserNameW(user,&size)||size<=1||!ProcessIdToSessionId(GetCurrentProcessId(),&session))return std::nullopt;
  return std::wstring(L"\\\\.\\pipe\\")+user+L"\\"+HAGEMI_PIPE_W+L"-s"+std::to_wstring(session);
}
inline bool same_user(HANDLE process){
  HANDLE own=nullptr,other=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&own))return false;
  Handle a(own);
  if(!OpenProcessToken(process,TOKEN_QUERY,&other))return false;
  Handle b(other);
  alignas(void*) std::array<BYTE,256> one{},two{};DWORD n=0,m=0;
  if(!GetTokenInformation(a.value,TokenUser,one.data(),static_cast<DWORD>(one.size()),&n)||
     !GetTokenInformation(b.value,TokenUser,two.data(),static_cast<DWORD>(two.size()),&m))return false;
  const auto* lhs=reinterpret_cast<const TOKEN_USER*>(one.data());
  const auto* rhs=reinterpret_cast<const TOKEN_USER*>(two.data());
  if(!IsValidSid(lhs->User.Sid)||!IsValidSid(rhs->User.Sid)||!EqualSid(lhs->User.Sid,rhs->User.Sid))return false;
  TOKEN_ELEVATION e{};DWORD got=0;
  if(!GetTokenInformation(b.value,TokenElevation,&e,sizeof(e),&got)||got!=sizeof(e)||e.TokenIsElevated)return false;
  alignas(void*) std::array<BYTE,256> data{};
  if(!GetTokenInformation(b.value,TokenIntegrityLevel,data.data(),static_cast<DWORD>(data.size()),&got))return false;
  const auto* label=reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(data.data());
  if(!IsValidSid(label->Label.Sid))return false;
  const auto count=*GetSidSubAuthorityCount(label->Label.Sid);
  return count&&*GetSidSubAuthority(label->Label.Sid,count-1)==SECURITY_MANDATORY_MEDIUM_RID;
}
enum class Pipe { absent,owned,busy,foreign };
inline Pipe pipe_state(const std::wstring& name,DWORD expected_pid,const fs::path& expected){
  Handle client(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
      SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
  if(!client.valid()){
    const DWORD e=GetLastError();return e==ERROR_FILE_NOT_FOUND?Pipe::absent:e==ERROR_PIPE_BUSY?Pipe::busy:Pipe::foreign;
  }
  ULONG pid=0;
  if(!expected_pid||!GetNamedPipeServerProcessId(client.value,&pid)||pid!=expected_pid)return Pipe::foreign;
  Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid));
  if(!process.valid()||WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT||!same_user(process.value))return Pipe::foreign;
  wchar_t image[32768]{};DWORD n=32768,own_session=0,other_session=0;
  if(!QueryFullProcessImageNameW(process.value,0,image,&n)||
     !hagemi::installer_root::detail::equal_name(std::wstring_view(image,n),expected.wstring())||
     !ProcessIdToSessionId(GetCurrentProcessId(),&own_session)||!ProcessIdToSessionId(pid,&other_session)||own_session!=other_session)return Pipe::foreign;
  return Pipe::owned;
}
inline int server(const fs::path& active){
  auto t=seed_deploy::user_tree(false);if(!t)return 81;
  const auto build=t->rime/L"build";
  if(!seed_deploy::hold_dir(*t,build)||!seed_deploy::nonempty_compiled(build/L"default.yaml")||
     !seed_deploy::nonempty_compiled(build/L"luna_pinyin.schema.yaml"))return 82;
  auto pipe=pipe_name();if(!pipe)return 83;
  const auto runtime=active/L"x64",app=runtime/L"WeaselServer.exe";
  if(pipe_state(*pipe,0,app)!=Pipe::absent)return 84;
  Handle job(CreateJobObjectW(nullptr,nullptr));JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if(!job.valid()||!SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return 85;
  auto command=L"\""+app.wstring()+L"\"";
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
  if(!CreateProcessW(app.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED,nullptr,runtime.c_str(),&si,&pi))return 86;
  Handle child(pi.hProcess),thread(pi.hThread);
  if(!AssignProcessToJobObject(job.value,child.value)||!same_user(child.value)||ResumeThread(thread.value)==DWORD(-1)){
    TerminateProcess(child.value,1);WaitForSingleObject(child.value,5000);return 87;
  }
  bool ready=false;
  for(unsigned i=0;i<160;++i){
    if(WaitForSingleObject(child.value,0)!=WAIT_TIMEOUT)return 88;
    const auto state=pipe_state(*pipe,pi.dwProcessId,app);
    if(state==Pipe::foreign)return 89;
    if(state==Pipe::owned){ready=true;break;}Sleep(250);
  }
  if(!ready)return 90;
  // No keystrokes or clipboard access; only the actual same-user/process pipe.
  // Stop only this fixture's own contained process, never another service.
  if(!TerminateJobObject(job.value,0)||WaitForSingleObject(child.value,10000)!=WAIT_OBJECT_0)return 91;
  for(unsigned i=0;i<40;++i){if(pipe_state(*pipe,0,app)==Pipe::absent)return 0;Sleep(250);}
  return 92;
}
inline int tip(const fs::path& active){
  // Fixture-specific script next to the parent-verified, protected test probe;
  // not a shipping script. No caller-controlled path or arbitrary TIP.
  wchar_t self[32768]{};DWORD n=GetModuleFileNameW(nullptr,self,32768);
  if(!n||n>=32768)return 93;
  const auto exe=fs::path(std::wstring(self,n)),root=exe.parent_path();
  if(exe.filename()!=L"HagemiIME-StandardRuntime-Probe.exe")return 93;
  const auto script=root/L"test_installed_tip_child.ps1";
  Handle h(CreateFileW(script.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION info{};
  if(!h.valid()||!seed_deploy::canonical_handle(h.value,script,false)||!GetFileInformationByHandle(h.value,&info)||info.nNumberOfLinks!=1)return 94;
  wchar_t sys[32768]{};UINT count=GetSystemDirectoryW(sys,32768);
  if(!count||count>=32768)return 95;
  const auto ps=fs::path(sys)/L"WindowsPowerShell"/L"v1.0"/L"powershell.exe";
  return seed_deploy::run(ps,L"-NoLogo -NoProfile -NonInteractive -File \""+script.wstring()+L"\"",active/L"x64",60000)?0:96;
}
} // namespace tip_server
