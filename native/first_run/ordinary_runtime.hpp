#pragma once
// Ordinary-user path and runtime helpers. No hosted-fixture mutation.
#include <shlobj.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <filesystem>
#include <vector>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include "../HagemiProductIdentity.hpp"
#include "runtime_gate/windows_runtime_gate.hpp"
#include "runtime_gate/windows_runtime_control.hpp"
namespace first_run {
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::detail::canonical_handle;
using hagemi::installer_root::detail::safe_absolute;
namespace fs=std::filesystem;
struct UserTree {fs::path roaming,rime;std::vector<Handle> held;};
inline bool hold_dir(UserTree& t,const fs::path& p){
  Handle h(CreateFileW(p.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
  if(!h.valid()||!canonical_handle(h.value,p,true))return false;
  t.held.emplace_back(std::move(h));return true;
}
inline bool make_dir(UserTree& t,const fs::path& p){
  if(!CreateDirectoryW(p.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return false;
  return hold_dir(t,p);
}
inline std::optional<UserTree> user_tree(bool create){
  PWSTR raw=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&raw))||!raw)return std::nullopt;
  fs::path parent(raw);CoTaskMemFree(raw);
  if(!safe_absolute(parent))return std::nullopt;
  UserTree t{parent,parent/L"HagemiIME"/L"Rime",{}};
  auto current=parent.root_path();
  for(const auto& part:parent.relative_path()){
    current/=part;if(!hold_dir(t,current))return std::nullopt;
  }
  if(create){
    if(!make_dir(t,parent/L"HagemiIME")||!make_dir(t,t.rime))return std::nullopt;
  }else if(!hold_dir(t,parent/L"HagemiIME")||!hold_dir(t,t.rime))return std::nullopt;
  return std::optional<UserTree>(std::move(t));
}
inline bool nonempty_compiled(const fs::path& p){
  Handle h(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION i{};
  return h.valid()&&canonical_handle(h.value,p,false)&&GetFileInformationByHandle(h.value,&i)&&
      i.nNumberOfLinks==1&&(i.nFileSizeHigh||i.nFileSizeLow);
}
inline bool run(const fs::path& app,const std::wstring& args,const fs::path& cwd,DWORD timeout){
  std::wstring command=L"\""+app.wstring()+L"\" "+args;
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
  HANDLE raw_job=CreateJobObjectW(nullptr,nullptr);
  Handle job(raw_job?raw_job:INVALID_HANDLE_VALUE);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if(!job.valid()||!SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return false;
  if(!CreateProcessW(app.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED|CREATE_NO_WINDOW,nullptr,cwd.c_str(),&si,&pi))return false;
  Handle child(pi.hProcess),thread(pi.hThread);
  if(!AssignProcessToJobObject(job.value,child.value)||ResumeThread(thread.value)==DWORD(-1)){
    TerminateProcess(child.value,1);WaitForSingleObject(child.value,5000);return false;
  }
  if(WaitForSingleObject(child.value,timeout)!=WAIT_OBJECT_0){
    TerminateJobObject(job.value,1);WaitForSingleObject(child.value,5000);return false;
  }
  DWORD code=0;return GetExitCodeProcess(child.value,&code)&&code==0;
}
inline std::optional<std::wstring> pipe_name(){
  wchar_t user[32768]{};DWORD size=32768,session=0;
  if(!GetUserNameW(user,&size)||size<=1||!ProcessIdToSessionId(GetCurrentProcessId(),&session))return std::nullopt;
  return std::wstring(L"\\\\.\\pipe\\")+user+L"\\"+HAGEMI_PIPE_W+L"-s"+std::to_wstring(session);
}
inline std::optional<bool> same_sid(HANDLE process){
  HANDLE own=nullptr,other=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&own))return std::nullopt;
  Handle a(own);
  if(!OpenProcessToken(process,TOKEN_QUERY,&other))return std::nullopt;
  Handle b(other);
  alignas(void*) std::array<BYTE,256> one{},two{};DWORD n=0,m=0;
  if(!GetTokenInformation(a.value,TokenUser,one.data(),static_cast<DWORD>(one.size()),&n)||
     !GetTokenInformation(b.value,TokenUser,two.data(),static_cast<DWORD>(two.size()),&m))return std::nullopt;
  const auto* lhs=reinterpret_cast<const TOKEN_USER*>(one.data());
  const auto* rhs=reinterpret_cast<const TOKEN_USER*>(two.data());
  if(!IsValidSid(lhs->User.Sid)||!IsValidSid(rhs->User.Sid))return std::nullopt;
  return EqualSid(lhs->User.Sid,rhs->User.Sid)!=FALSE;
}
inline bool same_user(HANDLE process){
  if(same_sid(process)!=std::optional<bool>(true))return false;
  HANDLE other=nullptr;if(!OpenProcessToken(process,TOKEN_QUERY,&other))return false;
  Handle b(other);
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
  if(!GetNamedPipeServerProcessId(client.value,&pid)||!pid||(expected_pid&&pid!=expected_pid))return Pipe::foreign;
  Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid));
  if(!process.valid()||WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT||!same_user(process.value))return Pipe::foreign;
  wchar_t image[32768]{};DWORD n=32768,own_session=0,other_session=0;
  if(!QueryFullProcessImageNameW(process.value,0,image,&n)||
     !hagemi::installer_root::detail::equal_name(std::wstring_view(image,n),expected.wstring())||
     !ProcessIdToSessionId(GetCurrentProcessId(),&own_session)||!ProcessIdToSessionId(pid,&other_session)||own_session!=other_session)return Pipe::foreign;
  return Pipe::owned;
}

inline std::optional<fs::path> system_powershell(){
  wchar_t sys[32768]{}; const auto n=GetSystemDirectoryW(sys,32768);
  if(!n||n>=32768)return std::nullopt;
  return fs::path(sys)/L"WindowsPowerShell"/L"v1.0"/L"powershell.exe";
}
inline bool regular_file(const fs::path& p){
  Handle h(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION info{};
  return h.valid()&&canonical_handle(h.value,p,false)&&GetFileInformationByHandle(h.value,&info)&&info.nNumberOfLinks==1;
}
inline bool missing(const fs::path& p){
  const DWORD attrs=GetFileAttributesW(p.c_str()),e=GetLastError();
  return attrs==INVALID_FILE_ATTRIBUTES&&(e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND);
}
inline bool configs_present(const UserTree& t){
  return regular_file(t.rime/L"default.custom.yaml")&&regular_file(t.rime/L"luna_pinyin.custom.yaml");
}
inline bool build_present(UserTree& t){
  const auto build=t.rime/L"build";
  // Hold the directory only during verification, not while deployer runs.
  UserTree check{t.roaming,t.rime,{}};
  return hold_dir(check,build)&&nonempty_compiled(build/L"default.yaml")&&nonempty_compiled(build/L"luna_pinyin.schema.yaml");
}
// Inspect the whole existing profile before seed/deploy. No traversal through
// a reparse point and no hard-linked regular file. Bound work conservatively;
// the profile remains user-controlled, so this is not a same-user security boundary.
inline bool scan_profile_tree(const fs::path& dir,unsigned depth,std::size_t& total){
  if(depth>64)return false;
  UserTree held{dir,dir,{}};
  if(!hold_dir(held,dir))return false;
  std::error_code ec;
  fs::directory_iterator it(dir,ec),end;
  if(ec)return false;
  while(it!=end){
    if(++total>200000)return false;
    const auto path=it->path();
    const auto attrs=GetFileAttributesW(path.c_str());
    if(attrs==INVALID_FILE_ATTRIBUTES||(attrs&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    if(attrs&FILE_ATTRIBUTE_DIRECTORY){
      if(!scan_profile_tree(path,depth+1,total))return false;
    }else if(!regular_file(path))return false;
    it.increment(ec);if(ec)return false;
  }
  return true;
}
inline bool profile_tree_safe(const fs::path& path){
  std::size_t total=0;
  return safe_absolute(path)&&scan_profile_tree(path,0,total);
}
// All sessions belonging to the same SID share the Roaming profile. Different
// users and original Weasel instances at other image paths are not terminated.
inline bool no_other_runtime(const fs::path& active){
  Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));if(!snapshot.valid())return false;
  PROCESSENTRY32W p{};p.dwSize=sizeof(p);if(!Process32FirstW(snapshot.value,&p))return false;
  do{
    if(!hagemi::installer_root::detail::equal_name(p.szExeFile,L"WeaselServer.exe")&&
       !hagemi::installer_root::detail::equal_name(p.szExeFile,L"WeaselDeployer.exe"))continue;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,p.th32ProcessID));
    if(!process.valid())return false;
    wchar_t image[32768]{};DWORD n=32768;
    if(!QueryFullProcessImageNameW(process.value,0,image,&n))return false;
    for(const auto name:{L"WeaselServer.exe",L"WeaselDeployer.exe"}){
      if(hagemi::installer_root::detail::equal_name(std::wstring_view(image,n),(active/L"x64"/name).wstring())){
        const auto same=same_sid(process.value);
        if(!same||*same)return false;
      }
    }
  }while(Process32NextW(snapshot.value,&p));
  return GetLastError()==ERROR_NO_MORE_FILES;
}
inline bool deploy_preflight(const fs::path& active,UserTree& t,const std::wstring& pipe){
  return profile_tree_safe(t.rime)&&no_other_runtime(active)&&
      pipe_state(pipe,0,active/L"x64"/L"WeaselServer.exe")==Pipe::absent;
}
// The caller owns the actual maintenance resource throughout this in-process
// write. No separate PowerShell writer can survive a parent crash without a
// lease. Existing bytes (even an empty file) are never replaced.
inline bool seed_missing_file(const fs::path& dir,const wchar_t* name,std::string_view bytes){
  const auto target=dir/name;
  if(!missing(target))return regular_file(target);
  GUID id{};if(FAILED(CoCreateGuid(&id)))return false;
  wchar_t guid[40]{};if(!StringFromGUID2(id,guid,40))return false;
  const auto temp=dir/(std::wstring(L".hagemi-seed-")+guid+L".tmp");
  bool flushed=false;
  {
    Handle f(CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!f.valid())return false;
    DWORD n=0;
    flushed=WriteFile(f.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&
      n==bytes.size()&&FlushFileBuffers(f.value);
  }
  // No MOVEFILE_REPLACE_EXISTING: preserve even an independently created winner.
  if(flushed&&MoveFileExW(temp.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH))return regular_file(target);
  const auto err=GetLastError();
  if(!DeleteFileW(temp.c_str()))return false;
  return flushed&&(err==ERROR_ALREADY_EXISTS||err==ERROR_FILE_EXISTS)&&regular_file(target);
}
inline bool seed_defaults_locked(UserTree& t,const hagemi::runtime_gate::Gate& owner){
  if(!owner.owns_maintenance_for(t.rime)||!profile_tree_safe(t.rime))return false;
  constexpr std::string_view ascii="patch:\n  ascii_composer/switch_key/Shift_L: commit_code\n  ascii_composer/switch_key/Shift_R: commit_code\n";
  constexpr std::string_view simplified="patch:\n  switches/@2/reset: 1\n";
  return seed_missing_file(t.rime,L"default.custom.yaml",ascii)&&
      seed_missing_file(t.rime,L"luna_pinyin.custom.yaml",simplified)&&configs_present(t);
}
inline bool deploy_after_seed(const fs::path& active,UserTree& t,const std::wstring& pipe){
  // No parent resource lease is held while waiting for Deployer. It must
  // acquire its own resource. Never delegate the parent lock.
  return configs_present(t)&&deploy_preflight(active,t,pipe)&&
      run(active/L"x64"/L"WeaselDeployer.exe",L"/deploy",active/L"x64",65000)&&build_present(t);
}
inline bool enable_tip(const fs::path& active){
  auto ps=system_powershell();if(!ps)return false;
  const auto runtime=active/L"x64",wrapper=runtime/L"first_run"/L"enable_installed_tip.ps1";
  return run(*ps,L"-NoLogo -NoProfile -NonInteractive -File \""+wrapper.wstring()+L"\"",runtime,60000);
}
inline bool actual_service_ready(const std::wstring& pipe,DWORD pid,const fs::path& image){
  namespace gate=hagemi::runtime_gate;
  const auto r=gate::control_request(pipe,image,pid,gate::runtime_ready_command,1000);
  return r.status==gate::ControlStatus::responded&&r.reply==gate::runtime_ready_reply;
}
struct OwnedServer {Handle job,process;DWORD pid=0;};
inline std::optional<OwnedServer> launch_server(const fs::path& active,const std::wstring& pipe){
  const auto runtime=active/L"x64",app=runtime/L"WeaselServer.exe";
  if(pipe_state(pipe,0,app)!=Pipe::absent||!no_other_runtime(active))return std::nullopt;
  HANDLE raw_job=CreateJobObjectW(nullptr,nullptr);
  Handle job(raw_job?raw_job:INVALID_HANDLE_VALUE);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if(!job.valid()||!SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return std::nullopt;
  auto command=L"\""+app.wstring()+L"\"";
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
  if(!CreateProcessW(app.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED,nullptr,runtime.c_str(),&si,&pi))return std::nullopt;
  Handle process(pi.hProcess),thread(pi.hThread);
  if(!AssignProcessToJobObject(job.value,process.value)||!same_user(process.value)||ResumeThread(thread.value)==DWORD(-1)){
    TerminateProcess(process.value,1);WaitForSingleObject(process.value,5000);return std::nullopt;
  }
  const auto deadline=GetTickCount64()+40000;
  while(GetTickCount64()<deadline){
    if(WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT)return std::nullopt;
    const auto state=pipe_state(pipe,pi.dwProcessId,app);
    if(state==Pipe::foreign)return std::nullopt;
    if(state==Pipe::owned&&actual_service_ready(pipe,pi.dwProcessId,app))return OwnedServer{std::move(job),std::move(process),pi.dwProcessId};
    Sleep(250);
  }
  return std::nullopt;
}
// Commit only after all steps succeed. Before this, destruction of this own
// Job terminates only the child we started. Never stop an existing server.
inline bool release_running(OwnedServer& s){
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  return SetInformationJobObject(s.job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits))&&
       WaitForSingleObject(s.process.value,0)==WAIT_TIMEOUT;
}
} // namespace first_run
