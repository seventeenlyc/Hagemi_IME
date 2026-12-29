#pragma once
// Hosted-only fixture: execute the installed, held seed and deployer from a true
// disposable standard account, not a shipping first-run entry point.
#include <shlobj.h>
#include <vector>
#include <optional>
#include <string>
#include <array>
namespace seed_deploy {
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::detail::canonical_handle;
using hagemi::installer_root::detail::safe_absolute;
namespace fs=std::filesystem;
struct UserTree {fs::path roaming,rime;std::vector<Handle> held;};
inline bool hold_dir(UserTree& t,const fs::path& p){
  Handle h(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
  if(!h.valid()||!canonical_handle(h.value,p,true))return false;
  t.held.emplace_back(std::move(h));return true;
}
inline bool make_dir(UserTree& t,const fs::path& p,bool fresh){
  if(!CreateDirectoryW(p.c_str(),nullptr)&&(fresh||GetLastError()!=ERROR_ALREADY_EXISTS))return false;
  return hold_dir(t,p);
}
inline std::optional<UserTree> user_tree(bool fresh){
  PWSTR raw=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&raw))||!raw)return std::nullopt;
  fs::path parent(raw);CoTaskMemFree(raw);
  if(!safe_absolute(parent))return std::nullopt;
  UserTree t{parent,parent/L"HagemiIME"/L"Rime",{}};
  auto current=parent.root_path();
  for(const auto& part:parent.relative_path()){
    current/=part;if(!hold_dir(t,current))return std::nullopt;
  }
  if(!make_dir(t,parent/L"HagemiIME",fresh)||!make_dir(t,t.rime,fresh))return std::nullopt;
  return std::optional<UserTree>(std::move(t));
}
// In this disposable fixture we only access exact own paths. Reject links,
// multiple links by using canonical handle checks and
// the fixed basename. The deployment is not authorized on an external profile.
inline std::optional<std::string> read_small(const fs::path& p,DWORD max=16384){
  Handle h(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION i{};
  if(!h.valid()||!canonical_handle(h.value,p,false)||!GetFileInformationByHandle(h.value,&i)||
     i.nNumberOfLinks!=1||i.nFileSizeHigh||i.nFileSizeLow>max)return std::nullopt;
  std::string bytes(i.nFileSizeLow,'\0');DWORD got=0;
  if(!ReadFile(h.value,bytes.data(),i.nFileSizeLow,&got,nullptr)||got!=i.nFileSizeLow)return std::nullopt;
  return bytes;
}
inline bool append_fixture_comment(const fs::path& p,std::string_view expected){
  Handle h(CreateFileW(p.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION i{};DWORD got=0;
  if(!h.valid()||!canonical_handle(h.value,p,false)||!GetFileInformationByHandle(h.value,&i)||
     i.nNumberOfLinks!=1||i.nFileSizeHigh||i.nFileSizeLow!=expected.size())return false;
  std::string seen(expected.size(),'\0');
  if(!ReadFile(h.value,seen.data(),static_cast<DWORD>(seen.size()),&got,nullptr)||got!=seen.size()||seen!=expected)return false;
  constexpr std::string_view comment="# existing disposable profile\n";
  DWORD written=0;
  return WriteFile(h.value,comment.data(),static_cast<DWORD>(comment.size()),&written,nullptr)&&written==comment.size()&&FlushFileBuffers(h.value);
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
  Handle job(CreateJobObjectW(nullptr,nullptr));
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
inline bool missing(const fs::path& p){
  const DWORD attrs=GetFileAttributesW(p.c_str());const DWORD e=GetLastError();
  return attrs==INVALID_FILE_ATTRIBUTES&&(e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND);
}
inline int execute(const fs::path& active,bool fresh){
  auto t=user_tree(fresh);if(!t)return 61;
  if(!missing(t->roaming/L"Rime"))return 70;
  const auto d=t->rime/L"default.custom.yaml",l=t->rime/L"luna_pinyin.custom.yaml";
  constexpr std::string_view defaults="patch:\n  ascii_composer/switch_key/Shift_L: commit_code\n  ascii_composer/switch_key/Shift_R: commit_code\n";
  constexpr std::string_view luna="patch:\n  switches/@2/reset: 1\n";
  constexpr std::string_view comment="# existing disposable profile\n";
  const auto expected_d=std::string(defaults)+(fresh?"":std::string(comment));
  const auto expected_l=std::string(luna)+(fresh?"":std::string(comment));
  if(!fresh&&(read_small(d)!=expected_d||read_small(l)!=expected_l))return 62;
  wchar_t sys[32768]{};UINT n=GetSystemDirectoryW(sys,32768);
  if(!n||n>=32768)return 63;
  fs::path ps=fs::path(sys)/L"WindowsPowerShell"/L"v1.0"/L"powershell.exe";
  const auto runtime=active/L"x64",seed=runtime/L"first_run"/L"initialize_rime_defaults.ps1";
  // No external path/flags, no profile loading, no execution policy override.
  if(!run(ps,L"-NoLogo -NoProfile -NonInteractive -File \""+seed.wstring()+L"\" -UserDataRoot \""+t->rime.wstring()+L"\"",runtime,45000))return 64;
  if(read_small(d)!=expected_d||read_small(l)!=expected_l)return 65;
  if(!run(runtime/L"WeaselDeployer.exe",L"/deploy",runtime,65000))return 66;
  const auto build=t->rime/L"build";
  if(!hold_dir(*t,build)||!nonempty_compiled(build/L"default.yaml")||!nonempty_compiled(build/L"luna_pinyin.schema.yaml"))return 67;
  if(read_small(d)!=expected_d||read_small(l)!=expected_l)return 68;
  // Fresh fixture creates controlled pre-existing valid config for the next
  // process; this is test preparation, never shipping behavior.
  if(fresh&&(!append_fixture_comment(d,defaults)||!append_fixture_comment(l,luna)))return 69;
  return missing(t->roaming/L"Rime")?0:70;
}
} // namespace seed_deploy
