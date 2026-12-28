#include "../setup_embedded/setup_transaction.hpp"
#include "../setup_embedded/payload.hpp"
#include "../../src/installer_session/windows_program_files_parent.hpp"
#include "../HagemiProductIdentity.hpp"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <array>
#include <filesystem>
#include <string>
#include <vector>
#ifndef HAGEMI_TRIAL_HOSTED_TEST
#error This trial launcher is only a hosted acceptance candidate
#endif
namespace fs=std::filesystem;
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::detail::canonical_handle;
using hagemi::installer_root::detail::safe_absolute;
namespace session=hagemi::installer_session;
namespace generation=hagemi::installer_generation;
namespace se=hagemi::setup_embedded;

bool hosted_trial(){
  const auto matches=[](const wchar_t* key,const wchar_t* expected){
    wchar_t value[128]{};
    const auto n=GetEnvironmentVariableW(key,value,128);
    return n&&n<128&&std::wstring_view(value)==expected;
  };
  return matches(L"GITHUB_ACTIONS",L"true")&&matches(L"RUNNER_ENVIRONMENT",L"github-hosted")&&
         matches(L"RUNNER_OS",L"Windows")&&matches(L"GITHUB_REPOSITORY",L"seventeenlyc/Hagemi_IME");
}
bool token_standard(HANDLE token){
  TOKEN_ELEVATION elevation{};DWORD got=0;
  if(!GetTokenInformation(token,TokenElevation,&elevation,sizeof(elevation),&got)||got!=sizeof(elevation)||elevation.TokenIsElevated)return false;
  alignas(DWORD) BYTE sid[SECURITY_MAX_SID_SIZE]{};DWORD size=sizeof(sid);HANDLE duplicate=nullptr;
  if(!CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,sid,&size)||
     !DuplicateTokenEx(token,TOKEN_QUERY,nullptr,SecurityIdentification,TokenImpersonation,&duplicate))return false;
  Handle identity(duplicate);BOOL admin=TRUE;
  if(!CheckTokenMembership(identity.value,sid,&admin)||admin)return false;
  alignas(void*) BYTE integrity[256]{};
  if(!GetTokenInformation(token,TokenIntegrityLevel,integrity,sizeof(integrity),&got)||
     got<sizeof(TOKEN_MANDATORY_LABEL)||got>sizeof(integrity))return false;
  auto label=reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(integrity);
  if(!IsValidSid(label->Label.Sid))return false;
  const auto n=*GetSidSubAuthorityCount(label->Label.Sid);
  if(!n)return false;
  const auto rid=*GetSidSubAuthority(label->Label.Sid,n-1);
  return rid>=SECURITY_MANDATORY_MEDIUM_RID&&rid<SECURITY_MANDATORY_HIGH_RID;
}
bool ordinary(){
  HANDLE thread=nullptr;
  if(OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&thread)){if(thread)CloseHandle(thread);return false;}
  if(GetLastError()!=ERROR_NO_TOKEN)return false;
  HANDLE raw=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,&raw))return false;
  Handle token(raw);return token_standard(token.value);
}
std::optional<fs::path> own_module(){
  std::vector<wchar_t> b(32768);
  auto n=GetModuleFileNameW(nullptr,b.data(),static_cast<DWORD>(b.size()));
  if(!n||n>=b.size())return std::nullopt;
  fs::path path(std::wstring(b.data(),n));
  if(!safe_absolute(path))return std::nullopt;
  return path;
}
struct HeldSelf {
  fs::path path;
  std::vector<Handle> handles;
};
std::optional<HeldSelf> hold_self(){
  auto path=own_module();if(!path)return std::nullopt;
  HeldSelf result{*path,{}};
  auto current=path->root_path();
  for(const auto& name:path->relative_path()){
    current/=name;
    const bool dir=current!=*path;
    Handle handle(CreateFileW(current.c_str(),dir?FILE_READ_ATTRIBUTES:GENERIC_READ,
        dir?FILE_SHARE_READ|FILE_SHARE_WRITE:FILE_SHARE_READ,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT|(dir?FILE_FLAG_BACKUP_SEMANTICS:FILE_ATTRIBUTE_NORMAL),nullptr));
    if(!handle.valid()||!canonical_handle(handle.value,current,dir))return std::nullopt;
    result.handles.emplace_back(std::move(handle));
  }
  return std::optional<HeldSelf>(std::move(result));
}
bool no_current_user_shadow(){
  constexpr wchar_t com[]=L"Software\\Classes\\CLSID\\{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}";
  constexpr wchar_t tip[]=L"Software\\Microsoft\\CTF\\TIP\\{EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6}";
  for(const auto view:{KEY_WOW64_64KEY,KEY_WOW64_32KEY})for(const wchar_t* path:{com,tip}){
    HKEY key=nullptr;
    const auto rc=RegOpenKeyExW(HKEY_CURRENT_USER,path,0,KEY_READ|view,&key);
    if(key)RegCloseKey(key);
    if(rc!=ERROR_FILE_NOT_FOUND&&rc!=ERROR_PATH_NOT_FOUND)return false;
  }
  return true;
}
int request_elevated(Action action){
  if(!ordinary()||!no_current_user_shadow()||action==Action::verify)return 3;
  auto self=hold_self();if(!self)return 4;
  const wchar_t* arg=action==Action::install?L"--install-elevated":L"--remove-elevated";
  SHELLEXECUTEINFOW execute{};execute.cbSize=sizeof(execute);
  execute.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC;
  execute.lpVerb=L"runas";execute.lpFile=self->path.c_str();execute.lpParameters=arg;
  const auto parent=self->path.parent_path();
  execute.lpDirectory=parent.c_str();execute.nShow=SW_SHOWNORMAL;
  if(!ShellExecuteExW(&execute)||!execute.hProcess)return 3;
  Handle child(execute.hProcess);
  DWORD code=1;
  if(WaitForSingleObject(child.value,300000)!=WAIT_OBJECT_0||!GetExitCodeProcess(child.value,&code))return 4;
  return static_cast<int>(code);
}
bool safe_user_leaf(const fs::path& p){
  if(!CreateDirectoryW(p.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return false;
  Handle h(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
      OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
  return h.valid()&&canonical_handle(h.value,p,true);
}
std::optional<fs::path> user_data(){
  PWSTR raw=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&raw))||!raw)return std::nullopt;
  fs::path parent(raw);CoTaskMemFree(raw);
  if(!safe_absolute(parent))return std::nullopt;
  const auto product=parent/L"HagemiIME",rime=product/L"Rime";
  if(!safe_user_leaf(product)||!safe_user_leaf(rime))return std::nullopt;
  return rime;
}
std::optional<Handle> start_fixed(const fs::path& app,std::wstring_view args,const fs::path& cwd){
  if(!ordinary())return std::nullopt;
  auto command=L"\""+app.wstring()+L"\"";
  if(!args.empty())command+=L" "+std::wstring(args);
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
  if(!CreateProcessW(app.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED,nullptr,cwd.c_str(),&si,&pi))return std::nullopt;
  Handle child(pi.hProcess),thread(pi.hThread);
  HANDLE raw=nullptr;DWORD own_session=0,child_session=0;
  const bool opened=OpenProcessToken(child.value,TOKEN_QUERY|TOKEN_DUPLICATE,&raw)!=FALSE;
  Handle token(opened?raw:INVALID_HANDLE_VALUE);
  if(!opened||!token_standard(token.value)||!ProcessIdToSessionId(GetCurrentProcessId(),&own_session)||
     !ProcessIdToSessionId(pi.dwProcessId,&child_session)||own_session!=child_session||
     ResumeThread(thread.value)==static_cast<DWORD>(-1)){
    TerminateProcess(child.value,1);return std::nullopt;
  }
  return std::optional<Handle>(std::move(child));
}
std::optional<std::wstring> pipe_name(){
  wchar_t user[32768]{};DWORD size=32768,session=0;
  if(!GetUserNameW(user,&size)||size<=1||!ProcessIdToSessionId(GetCurrentProcessId(),&session))return std::nullopt;
  return std::wstring(L"\\\\.\\pipe\\")+user+L"\\"+HAGEMI_PIPE_W+L"-s"+std::to_wstring(session);
}
enum class Running { absent,owned,busy,unknown };
Running inspect_server(const std::wstring& pipe,const fs::path& expected,DWORD required_pid=0){
  Handle client(CreateFileW(pipe.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
      SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
  if(!client.valid()){
    const auto e=GetLastError();
    return e==ERROR_FILE_NOT_FOUND?Running::absent:e==ERROR_PIPE_BUSY?Running::busy:Running::unknown;
  }
  ULONG pid=0;
  if(!GetNamedPipeServerProcessId(client.value,&pid)||!pid||(required_pid&&pid!=required_pid))return Running::unknown;
  Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid));
  if(!process.valid()||WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT)return Running::unknown;
  wchar_t image[32768]{};DWORD n=32768,own_session=0,other_session=0;
  if(!QueryFullProcessImageNameW(process.value,0,image,&n)||
     !hagemi::installer_root::detail::equal_name(std::wstring_view(image,n),expected.wstring())||
     !ProcessIdToSessionId(GetCurrentProcessId(),&own_session)||!ProcessIdToSessionId(pid,&other_session)||
     own_session!=other_session)return Running::unknown;
  HANDLE raw=nullptr;
  if(!OpenProcessToken(process.value,TOKEN_QUERY|TOKEN_DUPLICATE,&raw))return Running::unknown;
  Handle token(raw);
  return token_standard(token.value)?Running::owned:Running::unknown;
}
int start_installed(){
  if(!ordinary()||!no_current_user_shadow())return 3;
  Handle launch_lock(CreateMutexW(nullptr,TRUE,L"Local\\HagemiIME.TrialLauncher.v1"));
  if(!launch_lock.value||!launch_lock.valid()||GetLastError()==ERROR_ALREADY_EXISTS)return 4;
  auto parent=session::ProgramFilesParent::open();if(!parent)return 4;
  const auto active=parent->path()/L"HagemiIME"/L"active";
  auto proof=generation::VerifiedGeneration::open(active,se::generated::manifest_digest);
  if(!proof)return 4;
  const auto runtime=active/L"x64",server=runtime/L"WeaselServer.exe";
  auto name=pipe_name();if(!name)return 4;
  const auto status=inspect_server(*name,server);
  if(status==Running::owned)return 0;
  if(status!=Running::absent)return 4;
  auto user=user_data();if(!user)return 4;
  // Do not overwrite an existing deployed workspace just to start the IME.
  const auto compiled=*user/L"build"/L"default.yaml";
  const auto attrs=GetFileAttributesW(compiled.c_str());
  if(attrs==INVALID_FILE_ATTRIBUTES){
    const auto e=GetLastError();if(e!=ERROR_FILE_NOT_FOUND&&e!=ERROR_PATH_NOT_FOUND)return 4;
    auto deployer=start_fixed(runtime/L"WeaselDeployer.exe",L"/deploy",runtime);
    DWORD code=1;
    if(!deployer||WaitForSingleObject(deployer->value,90000)!=WAIT_OBJECT_0||
       !GetExitCodeProcess(deployer->value,&code)||code)return 4;
  }else if(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))return 4;
  if(inspect_server(*name,server)!=Running::absent)return 4;
  auto process=start_fixed(server,L"",runtime);if(!process)return 4;
  for(unsigned i=0;i<240;++i){
    if(WaitForSingleObject(process->value,0)!=WAIT_TIMEOUT)return 4;
    const auto status=inspect_server(*name,server,GetProcessId(process->value));
    if(status==Running::owned)return 0;
    if(status==Running::unknown)return 4;
    Sleep(250);
  }
  return 4;
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
  if(!hosted_trial()||!session::program_files_detail::native_amd64())return 3;
  int argc=0;auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);
  if(!argv)return 2;
  const std::wstring verb=argc==2?argv[1]:L"";
  LocalFree(argv);
  if(argc==2){
    if(verb==L"--install-elevated")return invoke_fixed_setup(Action::install);
    if(verb==L"--remove-elevated")return invoke_fixed_setup(Action::remove);
    if(verb==L"--verify-payload")return invoke_fixed_setup(Action::verify);
    if(verb==L"--start")return start_installed();
    return 2;
  }
  if(argc!=1||!ordinary())return 3;
  const int choice=MessageBoxW(nullptr,L"离线试用安装器（托管验证候选）\n是：安装或修复后启动输入法\n否：卸载（请先从托盘退出输入法）\n取消：不做任何更改",
    L"Hagemi IME",MB_YESNOCANCEL|MB_ICONINFORMATION|MB_DEFBUTTON3);
  if(choice==IDCANCEL)return 0;
  if(choice!=IDYES&&choice!=IDNO)return 2;
  if(choice==IDNO){
    auto name=pipe_name();auto folder=session::ProgramFilesParent::open();
    if(!name||!folder||inspect_server(*name,folder->path()/L"HagemiIME"/L"active"/L"x64"/L"WeaselServer.exe")!=Running::absent){
      MessageBoxW(nullptr,L"请先从托盘退出哈gemi输入法。未进行卸载。",L"Hagemi IME",MB_OK|MB_ICONWARNING);return 4;
    }
  }
  const auto result=request_elevated(choice==IDYES?Action::install:Action::remove);
  if(result!=0){MessageBoxW(nullptr,L"操作未完成。已保留事务状态；请检查日志后再处理。",L"Hagemi IME",MB_OK|MB_ICONWARNING);return result;}
  if(choice==IDNO)return 0;
  const int started=start_installed();
  if(started)MessageBoxW(nullptr,L"安装完成，但普通权限启动未成功。请勿以管理员身份运行输入服务。",L"Hagemi IME",MB_OK|MB_ICONWARNING);
  return started;
}
