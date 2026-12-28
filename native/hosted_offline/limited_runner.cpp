// Disposable Windows runner only; never on a developer PC. The owned
// server and test host run with a separately verified medium limited token.
#include "../../src/installer_session/windows_program_files_parent.hpp"
#include "../../src/installer_generation/windows_verify_generation.hpp"
#include "../../src/installer_root/windows_install_lease.hpp"
#include "../HagemiProductIdentity.hpp"
#include <windows.h>
#include <sddl.h>
#include <iostream>
#include <fstream>
#include <iterator>
#include <array>
#include <filesystem>
#include <string>

namespace fs=std::filesystem;
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::detail::canonical_handle;
namespace session=hagemi::installer_session;
constexpr std::string_view kDigest="22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257";
std::wstring environment(const wchar_t* key){
  wchar_t buffer[32768]{};
  const auto n=GetEnvironmentVariableW(key,buffer,32768);
  return n&&n<32768?std::wstring(buffer,n):std::wstring{};
}
bool hosted(){
  return environment(L"GITHUB_ACTIONS")==L"true"&&environment(L"RUNNER_OS")==L"Windows"&&
      environment(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
      environment(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME";
}
bool medium_no_admin(HANDLE token){
  TOKEN_ELEVATION e{};DWORD n=0;
  if(!GetTokenInformation(token,TokenElevation,&e,sizeof(e),&n)||n!=sizeof(e)||e.TokenIsElevated)return false;
  alignas(DWORD) BYTE admin[SECURITY_MAX_SID_SIZE]{};DWORD size=sizeof(admin);
  HANDLE raw=nullptr;
  if(!CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,admin,&size)||
     !DuplicateTokenEx(token,TOKEN_QUERY,nullptr,SecurityIdentification,TokenImpersonation,&raw))return false;
  Handle identity(raw);BOOL member=TRUE;
  if(!CheckTokenMembership(identity.value,admin,&member)||member)return false;
  alignas(void*) std::array<BYTE,256> level{};
  if(!GetTokenInformation(token,TokenIntegrityLevel,level.data(),static_cast<DWORD>(level.size()),&n)||
     n<sizeof(TOKEN_MANDATORY_LABEL)||n>level.size())return false;
  const auto* label=reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(level.data());
  if(!IsValidSid(label->Label.Sid))return false;
  const auto count=*GetSidSubAuthorityCount(label->Label.Sid);
  if(!count)return false;
  auto rid=*GetSidSubAuthority(label->Label.Sid,count-1);
  return rid>=SECURITY_MANDATORY_MEDIUM_RID&&rid<SECURITY_MANDATORY_HIGH_RID;
}
std::optional<Handle> limited_token(){
  HANDLE original=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE|TOKEN_ASSIGN_PRIMARY|TOKEN_ADJUST_DEFAULT,&original))return std::nullopt;
  Handle owner(original);
  HANDLE raw=nullptr;
  if(!CreateRestrictedToken(owner.value,DISABLE_MAX_PRIVILEGE|LUA_TOKEN,0,nullptr,0,nullptr,0,nullptr,&raw))return std::nullopt;
  Handle limited(raw);
  PSID medium=nullptr;
  if(!ConvertStringSidToSidW(L"S-1-16-8192",&medium))return std::nullopt;
  TOKEN_MANDATORY_LABEL label{};label.Label.Sid=medium;label.Label.Attributes=SE_GROUP_INTEGRITY;
  const bool set=SetTokenInformation(limited.value,TokenIntegrityLevel,&label,
      sizeof(label)+GetLengthSid(medium))!=FALSE;
  LocalFree(medium);
  if(!set||!medium_no_admin(limited.value))return std::nullopt;
  return std::optional<Handle>(std::move(limited));
}
bool process_medium(HANDLE process){
  HANDLE raw=nullptr;
  if(!OpenProcessToken(process,TOKEN_QUERY|TOKEN_DUPLICATE,&raw))return false;
  Handle token(raw);return medium_no_admin(token.value);
}
std::optional<Handle> start(HANDLE token,HANDLE job,const fs::path& application,
                            std::wstring_view args,const fs::path& cwd){
  auto command=L"\""+application.wstring()+L"\"";
  if(!args.empty())command+=L" "+std::wstring(args);
  STARTUPINFOW si{};si.cb=sizeof(si);
  wchar_t desktop[]=L"winsta0\\default";si.lpDesktop=desktop;
  PROCESS_INFORMATION pi{};
  // No fallback to an elevated process, no inherited shell command, no
  // interactive desktop DACL changes. The fixture must prove this works.
  if(!CreateProcessAsUserW(token,application.c_str(),command.data(),nullptr,nullptr,FALSE,
      CREATE_SUSPENDED,nullptr,cwd.c_str(),&si,&pi))return std::nullopt;
  Handle process(pi.hProcess),thread(pi.hThread);
  if(!AssignProcessToJobObject(job,process.value)||!process_medium(process.value)||
     ResumeThread(thread.value)==static_cast<DWORD>(-1)){
    TerminateProcess(process.value,1);WaitForSingleObject(process.value,5000);
    return std::nullopt;
  }
  return std::optional<Handle>(std::move(process));
}
bool success(HANDLE child,DWORD ms){
  DWORD code=1;
  return WaitForSingleObject(child,ms)==WAIT_OBJECT_0&&GetExitCodeProcess(child,&code)&&code==0;
}
int wmain(int argc,wchar_t**){
  if(argc!=1||!hosted()||!session::program_files_detail::elevated_installer())return 2;
  auto parent=session::ProgramFilesParent::open();if(!parent)return 3;
  const auto root=parent->path()/L"HagemiIME",active=root/L"active";
  auto lease=hagemi::installer_root::InstallLease::try_acquire(root);
  auto proof=hagemi::installer_generation::VerifiedGeneration::open(active,kDigest);
  if(!lease||!proof)return 4;
  const auto runtime=active/L"x64";
  const auto server=runtime/L"WeaselServer.exe",deploy=runtime/L"WeaselDeployer.exe";
  wchar_t module[32768]{};
  const DWORD len=GetModuleFileNameW(nullptr,module,32768);
  if(!len||len>=32768)return 5;
  const auto work=fs::path(std::wstring(module,len)).parent_path();
  const auto host=work/L"HagemiInstalledOfflineHost.exe";
  Handle host_file(CreateFileW(host.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  if(!host_file.valid()||!canonical_handle(host_file.value,host,false))return 6;
  auto limited=limited_token();if(!limited)return 7;
  // Explicitly disable any offline-provider synthetic override. The actual
  // installed runtime uses its default local Rime data and real user profile.
  if(!SetEnvironmentVariableW(L"HAGEMI_HOSTED_OFFLINE_SMOKE",L"1")||
     !SetEnvironmentVariableW(L"HAGEMI_SYNTHETIC_E2E",L"0")||
     !SetEnvironmentVariableW(L"HAGEMI_LOCAL_MOCK_PREVIEW",L"0"))return 8;
  wchar_t user[32768]{};DWORD user_size=32768;
  if(!GetUserNameW(user,&user_size)||user_size<=1)return 9;
  const auto pipe=std::wstring(L"\\\\.\\pipe\\")+user+L"\\"+HAGEMI_PIPE_W;
  if(WaitNamedPipeW(pipe.c_str(),0)||GetLastError()!=ERROR_FILE_NOT_FOUND)return 10;
  Handle job(CreateJobObjectW(nullptr,nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if(!job.valid()||!job.value||!SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return 11;
  auto deployer=start(limited->value,job.value,deploy,L"/deploy",runtime);
  if(!deployer||!success(deployer->value,90000))return 12;
  auto child=start(limited->value,job.value,server,L"",runtime);
  if(!child)return 13;
  bool ready=false;
  for(unsigned i=0;i<120;++i){
    if(WaitForSingleObject(child->value,0)!=WAIT_TIMEOUT)return 14;
    if(WaitNamedPipeW(pipe.c_str(),200)){ready=true;break;}
    Sleep(250);
  }
  if(!ready)return 15;
  Sleep(1500);
  std::cout<<"Actual installed server token verified medium/non-admin; product pipe ready\n";
  const auto trace=work/L"hagemi_scope_smoke.trace";
  if(GetFileAttributesW(trace.c_str())!=INVALID_FILE_ATTRIBUTES||GetLastError()!=ERROR_FILE_NOT_FOUND)return 16;
  auto smoke=start(limited->value,job.value,host,L"--installed-offline-smoke",work);
  if(!smoke||!success(smoke->value,60000)){
    DWORD exit=0;if(smoke&&GetExitCodeProcess(smoke->value,&exit))std::cerr<<"Offline host exit="<<exit<<"\n";
    return 16;
  }
  std::ifstream transcript(trace,std::ios::binary);
  const std::string evidence{std::istreambuf_iterator<char>(transcript),std::istreambuf_iterator<char>()};
  if(!transcript.is_open()||evidence.size()>32768||
     evidence.find("Actual installed offline TSF two native text commits, medium non-elevated token, no fixture AI PASS")==std::string::npos)return 16;
  std::cout<<evidence;
  auto stop=start(limited->value,job.value,server,L"/q",runtime);
  if(!stop||!success(stop->value,15000)||!success(child->value,15000))return 17;
  std::cout<<"Actual installed server ordinary-token offline synthetic TSF input and shutdown PASS\n";
  return 0;
}
