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
struct UserTree {
  fs::path rime;
  std::vector<Handle> held;
};
bool hold_user_directory(UserTree& tree,const fs::path& p,bool create){
  if(create&&!CreateDirectoryW(p.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return false;
  Handle h(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
      OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
  if(!h.valid()||!canonical_handle(h.value,p,true))return false;
  tree.held.emplace_back(std::move(h));
  return true;
}
std::optional<UserTree> user_data(){
  PWSTR raw=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&raw))||!raw)return std::nullopt;
  fs::path parent(raw);CoTaskMemFree(raw);
  if(!safe_absolute(parent))return std::nullopt;
  const auto product=parent/L"HagemiIME",rime=product/L"Rime";
  UserTree tree{rime,{}};
  auto current=parent.root_path();
  for(const auto& part:parent.relative_path()){
    current/=part;if(!hold_user_directory(tree,current,false))return std::nullopt;
  }
  if(!hold_user_directory(tree,product,true)||!hold_user_directory(tree,rime,true))return std::nullopt;
  return std::optional<UserTree>(std::move(tree));
}
std::optional<Handle> start_fixed(const fs::path& app,std::wstring_view args,const fs::path& cwd,DWORD& error){
  if(!ordinary())return std::nullopt;
  auto command=L"\""+app.wstring()+L"\"";
  if(!args.empty())command+=L" "+std::wstring(args);
  STARTUPINFOW si{};si.cb=sizeof(si);
  PROCESS_INFORMATION pi{};
  // Inherit the already-connected, verified current interactive desktop.
  // No token replacement, no arbitrary desktop selection or ACL changes.
  if(!CreateProcessW(app.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED,nullptr,cwd.c_str(),&si,&pi)){
    error=GetLastError();return std::nullopt;
  }
  Handle child(pi.hProcess),thread(pi.hThread);
  HANDLE raw=nullptr;DWORD own_session=0,child_session=0;
  const bool opened=OpenProcessToken(child.value,TOKEN_QUERY|TOKEN_DUPLICATE,&raw)!=FALSE;
  Handle token(opened?raw:INVALID_HANDLE_VALUE);
  if(!opened||!token_standard(token.value)||!ProcessIdToSessionId(GetCurrentProcessId(),&own_session)||
     !ProcessIdToSessionId(pi.dwProcessId,&child_session)||own_session!=child_session||
     ResumeThread(thread.value)==static_cast<DWORD>(-1)){
    error=GetLastError();TerminateProcess(child.value,1);return std::nullopt;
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
bool connected_default_desktop(){
  // Force this GUI parent to initialize USER32 before launching a child.
  // Validate the actual inherited station/desktop; never switch it.
  MSG msg{};PeekMessageW(&msg,nullptr,0,0,PM_NOREMOVE);
  auto station=GetProcessWindowStation();
  auto desktop=GetThreadDesktop(GetCurrentThreadId());
  wchar_t name[128]{};DWORD needed=0;
  if(!station||!GetUserObjectInformationW(station,UOI_NAME,name,sizeof(name),&needed)||
     !hagemi::installer_root::detail::equal_name(name,L"WinSta0"))return false;
  name[0]=L'\0';
  return desktop&&GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name),&needed)&&
     hagemi::installer_root::detail::equal_name(name,L"Default");
}
int start_installed(){
  if(!ordinary()||!no_current_user_shadow())return 3;
  if(!connected_default_desktop())return 64;
  Handle launch_lock(CreateMutexW(nullptr,FALSE,L"Local\\HagemiIME.TrialLauncher.v1"));
  if(!launch_lock.value||!launch_lock.valid())return 50;
  const auto wait=WaitForSingleObject(launch_lock.value,0);
  if(wait!=WAIT_OBJECT_0){if(wait==WAIT_ABANDONED)ReleaseMutex(launch_lock.value);return 50;}
  struct Release{HANDLE h;~Release(){ReleaseMutex(h);}} lock{launch_lock.value};
  auto parent=session::ProgramFilesParent::open();if(!parent)return 51;
  const auto active=parent->path()/L"HagemiIME"/L"active";
  auto proof=generation::VerifiedGeneration::open(active,se::generated::manifest_digest);
  if(!proof)return 52;
  const auto runtime=active/L"x64",server=runtime/L"WeaselServer.exe";
  auto name=pipe_name();if(!name)return 53;
  const auto status=inspect_server(*name,server);
  if(status==Running::owned)return 0;
  if(status!=Running::absent)return 54;
  auto user=user_data();if(!user)return 55;
  const auto build=user->rime/L"build",compiled=build/L"default.yaml";
  const auto buildAttrs=GetFileAttributesW(build.c_str());
  if(buildAttrs!=INVALID_FILE_ATTRIBUTES){
    if(!hold_user_directory(*user,build,false))return 56;
  }else if(GetLastError()!=ERROR_FILE_NOT_FOUND&&GetLastError()!=ERROR_PATH_NOT_FOUND)return 56;
  const auto attrs=GetFileAttributesW(compiled.c_str());
  if(attrs==INVALID_FILE_ATTRIBUTES){
    const auto e=GetLastError();if(e!=ERROR_FILE_NOT_FOUND&&e!=ERROR_PATH_NOT_FOUND)return 56;
    DWORD creation_error=0;auto deployer=start_fixed(runtime/L"WeaselDeployer.exe",L"/deploy",runtime,creation_error);
    DWORD code=1;
    if(!deployer)return creation_error?static_cast<int>(10000+creation_error):57;
    if(WaitForSingleObject(deployer->value,90000)!=WAIT_OBJECT_0)return 58;
    if(!GetExitCodeProcess(deployer->value,&code))return 63;
    // Preserve exact nonzero child exit, including NTSTATUS loader results.
    if(code)return static_cast<int>(code);
    if(!hold_user_directory(*user,build,false))return 56;
  }else if(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))return 56;
  Handle compiled_file(CreateFileW(compiled.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
       nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  if(!compiled_file.valid()||!canonical_handle(compiled_file.value,compiled,false))return 56;
  if(inspect_server(*name,server)!=Running::absent)return 54;
  DWORD creation_error=0;auto process=start_fixed(server,L"",runtime,creation_error);if(!process)return creation_error?static_cast<int>(10000+creation_error):59;
  for(unsigned i=0;i<360;++i){
    if(WaitForSingleObject(process->value,0)!=WAIT_TIMEOUT){
      DWORD code=0;if(GetExitCodeProcess(process->value,&code)&&code)return static_cast<int>(code);return 60;
    }
    const auto state=inspect_server(*name,server,GetProcessId(process->value));
    if(state==Running::owned)return 0;
    if(state==Running::unknown)return 61;
    Sleep(250);
  }
  return 62;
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
  // This unsigned, hosted-only candidate has no trustworthy publisher or
  // protected mapped-image handoff. Never elevate a reopened user path.
  // The actual setup bootstrap will be an explicit, separately reviewed
  // administrator-manifest executable; the ordinary launcher never requests UAC.
  MessageBoxW(nullptr,L"此托管验证候选不支持交互式安装。仅支持已验收的固定测试入口。",L"Hagemi IME",MB_OK|MB_ICONINFORMATION);
  return 3;
}
