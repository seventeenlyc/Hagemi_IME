// Disposable Windows runner only; never on a developer PC. The owned
// server and test host run with a separately verified medium limited token.
#include "../../src/installer_session/windows_program_files_parent.hpp"
#include "../../src/installer_generation/windows_verify_generation.hpp"
#include "../../src/installer_root/windows_install_lease.hpp"
#include "../HagemiProductIdentity.hpp"
#include <windows.h>
#include <sddl.h>
#include <aclapi.h>
#include <shlobj.h>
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
      CREATE_SUSPENDED,nullptr,cwd.c_str(),&si,&pi)){
    std::cerr<<"CreateProcessAsUser failed GetLastError="<<GetLastError()<<"\n";return std::nullopt;
  }
  Handle process(pi.hProcess),thread(pi.hThread);
  const bool assigned=AssignProcessToJobObject(job,process.value)!=FALSE;
  if(!assigned)std::cerr<<"AssignProcessToJobObject failed "<<GetLastError()<<"\n";
  DWORD caller_session=0,child_session=0;
  const bool same_session=ProcessIdToSessionId(GetCurrentProcessId(),&caller_session)&&
     ProcessIdToSessionId(pi.dwProcessId,&child_session)&&caller_session==child_session;
  const bool medium=assigned&&same_session&&process_medium(process.value);
  if(assigned&&!medium)std::cerr<<"Child token not verified medium/non-admin\n";
  const bool resumed=medium&&ResumeThread(thread.value)!=static_cast<DWORD>(-1);
  if(medium&&!resumed)std::cerr<<"ResumeThread failed "<<GetLastError()<<"\n";
  if(!resumed){
    TerminateProcess(process.value,1);WaitForSingleObject(process.value,5000);
    return std::nullopt;
  }
  return std::optional<Handle>(std::move(process));
}
bool success(HANDLE child,DWORD ms){
  DWORD code=1;
  return WaitForSingleObject(child,ms)==WAIT_OBJECT_0&&GetExitCodeProcess(child,&code)&&code==0;
}
bool installed_access(HANDLE token,const fs::path& active,const hagemi::installer_generation::Manifest& manifest){
  HANDLE impersonation_raw=nullptr;
  if(!DuplicateTokenEx(token,TOKEN_QUERY,nullptr,SecurityImpersonation,TokenImpersonation,&impersonation_raw))return false;
  Handle impersonation(impersonation_raw);
  const auto check=[&](const fs::path& relative,bool executable){
    Handle file(CreateFileW((active/relative).c_str(),READ_CONTROL,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file.valid()||!canonical_handle(file.value,active/relative,false))return false;
    PSECURITY_DESCRIPTOR descriptor=nullptr;
    if(GetSecurityInfo(file.value,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|GROUP_SECURITY_INFORMATION|
        DACL_SECURITY_INFORMATION,nullptr,nullptr,nullptr,nullptr,&descriptor)!=ERROR_SUCCESS||!descriptor)return false;
    struct FreeDescriptor{PSECURITY_DESCRIPTOR value;~FreeDescriptor(){LocalFree(value);}} free{descriptor};
    GENERIC_MAPPING mapping{FILE_GENERIC_READ,FILE_GENERIC_WRITE,FILE_GENERIC_EXECUTE,FILE_ALL_ACCESS};
    auto grants=[&](DWORD mask,bool expected){
      DWORD granted=0, size=1024;BOOL allowed=FALSE;
      alignas(PRIVILEGE_SET) BYTE privileges[1024]{};
      MapGenericMask(&mask,&mapping);
      return AccessCheck(descriptor,impersonation.value,mask,&mapping,
          reinterpret_cast<PRIVILEGE_SET*>(privileges),&size,&granted,&allowed)&&
          (allowed!=FALSE)==expected&&(!expected||(granted&mask)==mask);
    };
    return grants(GENERIC_READ,true)&&grants(FILE_EXECUTE,executable)&&
           grants(FILE_WRITE_DATA,false)&&grants(FILE_APPEND_DATA,false)&&
           grants(DELETE,false)&&grants(WRITE_DAC,false)&&grants(WRITE_OWNER,false);
  };
  unsigned pe=0,data=0;
  for(const auto& entry:manifest.files){
    const auto path=hagemi::installer_generation::win_detail::native_path(entry.path);
    const auto arch=path.parent_path().wstring(),ext=path.extension().wstring();
    using hagemi::installer_root::detail::equal_name;
    const bool executable=(equal_name(arch,L"x64")||equal_name(arch,L"x86"))&&
                          (equal_name(ext,L".exe")||equal_name(ext,L".dll"));
    if(!check(path,executable)){std::cerr<<"Installed ACL access policy mismatch\n";return false;}
    executable?++pe:++data;
  }
  if(pe!=11||data!=74||!check(L"generation.manifest",false))return false;
  std::cout<<"Installed ordinary-token access: 11 PE RX, 74 data/license + manifest R, writes/delete/ACL changes denied PASS\n";
  return true;
}
// Establish the product-owned user folder using the same limited token that
// will run the runtime. Never create it with the elevated supervisor.
bool prepare_user_data(){
  HANDLE raw=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,&raw))return false;
  Handle token(raw);
  if(!medium_no_admin(token.value))return false;
  PWSTR roaming=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&roaming))||!roaming)return false;
  fs::path parent(roaming);CoTaskMemFree(roaming);
  const auto create=[](const fs::path& path){
    if(!CreateDirectoryW(path.c_str(),nullptr))return false;
    Handle h(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
    return h.valid()&&canonical_handle(h.value,path,true);
  };
  const auto root=parent/L"HagemiIME";
  if(!create(root)||!create(root/L"Rime"))return false;
  Handle marker(CreateFileW((root/L"Rime"/L"hosted-fixture.txt").c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  constexpr char marker_text[]="owned-hosted-fixture";
  DWORD written=0;
  return marker.valid()&&WriteFile(marker.value,marker_text,sizeof(marker_text)-1,&written,nullptr)&&written==sizeof(marker_text)-1;

}
// Connect only for server identity, no data or commands. Identification
// QoS prevents a pipe server from impersonating the elevated test supervisor.
enum class PipeIdentity { absent, owned, foreign, unavailable };
PipeIdentity pipe_identity(const std::wstring& name,DWORD wanted,DWORD* error=nullptr){
  if(error)*error=0;
  Handle client(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
      SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
  if(!client.valid()){
    const auto e=GetLastError();if(error)*error=e;
    return e==ERROR_FILE_NOT_FOUND?PipeIdentity::absent:PipeIdentity::unavailable;
  }
  ULONG actual=0;
  if(!GetNamedPipeServerProcessId(client.value,&actual)||!actual){if(error)*error=GetLastError();return PipeIdentity::unavailable;}
  return actual==wanted?PipeIdentity::owned:PipeIdentity::foreign;
}
void diagnose_owned_server(HANDLE process){
  const auto pid=GetProcessId(process);
  EnumWindows([](HWND window,LPARAM parameter)->BOOL{
    DWORD window_pid=0;GetWindowThreadProcessId(window,&window_pid);
    if(window_pid!=static_cast<DWORD>(parameter))return TRUE;
    wchar_t name[256]{},title[256]{};
    GetClassNameW(window,name,256);GetWindowTextW(window,title,256);
    std::wcerr<<L"Owned server window class="<<name<<L" title="<<title<<L" visible="<<IsWindowVisible(window)<<L"\n";
    return TRUE;
  },static_cast<LPARAM>(pid));
  WIN32_FIND_DATAW data{};
  const auto search=FindFirstFileW(L"\\\\.\\pipe\\*", &data);
  if(search!=INVALID_HANDLE_VALUE){
    do {
      const std::wstring name(data.cFileName);
      // Report only names belonging to the fixed product, not unrelated pipes.
      if(name.find(HAGEMI_PIPE_W)!=std::wstring::npos)std::wcerr<<L"Product pipe inventory: "<<name<<L"\n";
    }while(FindNextFileW(search,&data));
    FindClose(search);
  }
}
int wmain(int argc,wchar_t** argv){
  const bool preflight=argc==2&&std::wstring_view(argv[1])==L"--preflight";
  const bool bootstrap=argc==2&&std::wstring_view(argv[1])==L"--bootstrap";
  const bool trial=bootstrap||(argc==2&&std::wstring_view(argv[1])==L"--trial");
  if(argc==2&&std::wstring_view(argv[1])==L"--prepare-user")
    return hosted()&&prepare_user_data()?0:2;
  if((argc!=1&&!preflight&&!trial)||!hosted()||!session::program_files_detail::elevated_installer())return 2;
  auto parent=session::ProgramFilesParent::open();if(!parent)return 3;
  const auto root=parent->path()/L"HagemiIME",active=root/L"active";
  wchar_t user[32768]{};DWORD user_size=32768;
  if(!GetUserNameW(user,&user_size)||user_size<=1)return 9;
  DWORD session_id=0;
  if(!ProcessIdToSessionId(GetCurrentProcessId(),&session_id))return 9;
  // Match pinned upstream GetPipeName: user + product + session suffix.
  const auto pipe=std::wstring(L"\\\\.\\pipe\\")+user+L"\\"+HAGEMI_PIPE_W+L"-s"+std::to_wstring(session_id);
  if(preflight){
    if(GetFileAttributesW(root.c_str())!=INVALID_FILE_ATTRIBUTES||GetLastError()!=ERROR_FILE_NOT_FOUND||
       pipe_identity(pipe,0)!=PipeIdentity::absent)return 10;
    return 0;
  }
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
  auto limited=limited_token();if(!limited||!installed_access(limited->value,active,proof->manifest()))return 7;
  // Explicitly disable any offline-provider synthetic override. The actual
  // installed runtime uses its default local Rime data and real user profile.
  if(!SetEnvironmentVariableW(L"HAGEMI_HOSTED_OFFLINE_SMOKE",L"1")||
     !SetEnvironmentVariableW(L"HAGEMI_SYNTHETIC_E2E",L"0")||
     !SetEnvironmentVariableW(L"HAGEMI_LOCAL_MOCK_PREVIEW",L"0"))return 8;
  if(pipe_identity(pipe,0)!=PipeIdentity::absent)return 10;
  // Own a temporary server instance only to prove the identity predicate
  // refuses an unexpected PID. No protocol data and no existing pipe touched.
  {
    Handle fixture(CreateNamedPipeW(pipe.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,256,256,0,nullptr));
    if(!fixture.valid()||pipe_identity(pipe,0)!=PipeIdentity::foreign)return 10;
  }
  if(pipe_identity(pipe,0)!=PipeIdentity::absent)return 10;
  Handle job(CreateJobObjectW(nullptr,nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if(!job.valid()||!job.value||!SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return 11;
  std::optional<Handle> child;
  if(trial){
    const auto candidate=work/L"HagemiIME-HostedTrial-Candidate.exe";
    Handle candidate_file(CreateFileW(candidate.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!candidate_file.valid()||!canonical_handle(candidate_file.value,candidate,false)){std::cerr<<"Trial candidate canonical file denied\n";return 12;}
    const auto setup=bootstrap?work/L"HagemiIME-HostedBootstrap.exe":candidate;
    Handle bootstrap_file(CreateFileW(setup.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!bootstrap_file.valid()||!canonical_handle(bootstrap_file.value,setup,false))return 12;
    if(bootstrap){
      // A real requireAdministrator image must refuse ordinary credentials:
      // either Windows refuses creation (740) or the actual medium child
      // rejects its fixed install verb. Never resume an elevated child.
      auto cmd=L"\""+setup.wstring()+L"\" --install";
      STARTUPINFOW startup{};startup.cb=sizeof(startup);
      wchar_t desktop[]=L"winsta0\\default";startup.lpDesktop=desktop;
      PROCESS_INFORMATION pi{};
      if(!CreateProcessAsUserW(limited->value,setup.c_str(),cmd.data(),nullptr,nullptr,FALSE,
             CREATE_SUSPENDED,nullptr,work.c_str(),&startup,&pi)){
        if(GetLastError()!=ERROR_ELEVATION_REQUIRED)return 12;
      }else{
        Handle proc(pi.hProcess),thread(pi.hThread);
        DWORD child_session=0,code=0;
        if(!AssignProcessToJobObject(job.value,proc.value)||!process_medium(proc.value)||
           !ProcessIdToSessionId(pi.dwProcessId,&child_session)||child_session!=session_id||
           ResumeThread(thread.value)==static_cast<DWORD>(-1)){
          TerminateProcess(proc.value,1);return 12;
        }
        if(WaitForSingleObject(proc.value,15000)!=WAIT_OBJECT_0||
           !GetExitCodeProcess(proc.value,&code)||code!=3)return 12;
      }
      std::cout<<"RequireAdministrator bootstrap ordinary-token install refused PASS\n";
    }

    // The installed trial candidate must refuse privileged operation when
    // started with the actual ordinary token. No UAC prompt is accepted by CI.
    auto denied=start(limited->value,job.value,candidate,L"--install-elevated",work);
    DWORD denied_code=0;
    if(!denied||WaitForSingleObject(denied->value,15000)!=WAIT_OBJECT_0||
       !GetExitCodeProcess(denied->value,&denied_code)||denied_code!=3){std::cerr<<"Trial ordinary elevated verb refusal exit="<<denied_code<<"\n";return 12;}
    auto prepare=start(limited->value,job.value,fs::path(std::wstring(module,len)),L"--prepare-user",work);
    if(!prepare||!success(prepare->value,15000)){std::cerr<<"Trial ordinary user sentinel preparation failed\n";return 12;}
    // Explicitly test absence before starting anything; the candidate
    // is a verifier, not an automatic launcher. This direct supervisor path
    // is the same real ordinary-token launch previously proven in #51.
    auto absent=start(limited->value,job.value,candidate,L"--verify-running",work);
    DWORD absent_code=0;
    if(!absent||WaitForSingleObject(absent->value,15000)!=WAIT_OBJECT_0||
       !GetExitCodeProcess(absent->value,&absent_code)||absent_code!=54){
      std::cerr<<"Trial absent runtime verification exit="<<absent_code<<"\n";return 12;
    }
    auto deployer=start(limited->value,job.value,deploy,L"/deploy",runtime);
    if(!deployer||!success(deployer->value,90000)){
      DWORD code=0;if(deployer)GetExitCodeProcess(deployer->value,&code);
      std::cerr<<"Direct ordinary deployer exit="<<code<<"\n";return 12;
    }
    child=start(limited->value,job.value,server,L"",runtime);
    if(!child)return 13;
    const auto pid=GetProcessId(child->value);
    bool ready=false;
    for(unsigned i=0;i<360;++i){
      if(WaitForSingleObject(child->value,0)!=WAIT_TIMEOUT)return 14;
      const auto state=pipe_identity(pipe,pid);
      if(state==PipeIdentity::foreign)return 15;
      if(state==PipeIdentity::owned){ready=true;break;}
      Sleep(250);
    }
    if(!ready)return 15;
    // Independently exercise verifier twice. It must not launch or replace
    // the existing service. Both token and pipe identity remain exact.
    for(unsigned i=0;i<2;++i){
      auto check=start(limited->value,job.value,candidate,L"--verify-running",work);
      if(!check||!success(check->value,15000)||pipe_identity(pipe,pid)!=PipeIdentity::owned){
        DWORD code=0;if(check)GetExitCodeProcess(check->value,&code);
        std::cerr<<"Read-only candidate verification exit="<<code<<"\n";return 13;
      }
    }
    // Direct administrator uninstall must not bypass the runtime gate.
    // This supervisor already has the actual hosted admin token; no UAC or
    // external executable is used. Verify the durable journal byte-for-byte.
    const auto journal=active.parent_path()/L"journal.v1";
    const auto read_journal=[&](){
      std::ifstream f(journal,std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>());
    };
    const auto before=read_journal();if(before.empty())return 13;
    // Keep the exact verified generation and live owned process handles,
    // but let the real removal transaction acquire its own InstallLease.
    // Otherwise the test would merely observe our own lock contention.
    lease.reset();
    auto command=L"\""+setup.wstring()+L"\" "+(bootstrap?L"--uninstall":L"--remove-elevated");
    STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
    if(!CreateProcessW(setup.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,work.c_str(),&si,&pi))return 13;
    Handle removal(pi.hProcess),removal_thread(pi.hThread);
    DWORD remove_code=0;
    if(WaitForSingleObject(removal.value,15000)!=WAIT_OBJECT_0||
       !GetExitCodeProcess(removal.value,&remove_code)||remove_code!=7||
       read_journal()!=before||pipe_identity(pipe,pid)!=PipeIdentity::owned){
      std::cerr<<"Direct admin remove while owned runtime active did not safely refuse: "<<remove_code<<"\n";return 13;
    }
    auto reacquired=hagemi::installer_root::InstallLease::try_acquire(root);
    if(!reacquired)return 13;
    lease.emplace(std::move(*reacquired));
    auto refreshed=hagemi::installer_generation::VerifiedGeneration::open(active,kDigest);
    if(!refreshed||!refreshed->held_manifest_digest()||*refreshed->held_manifest_digest()!=kDigest||
       read_journal()!=before||pipe_identity(pipe,pid)!=PipeIdentity::owned||
       !process_medium(child->value))return 13;
    proof.emplace(std::move(*refreshed));
    std::cout<<"Direct elevated uninstall while actual server running refused, journal unchanged and lease reverified PASS\n";
    std::cout<<"Direct ordinary runtime launch and read-only candidate verified same owned server twice PASS\n";
  }else{
  auto prepare=start(limited->value,job.value,fs::path(std::wstring(module,len)),L"--prepare-user",work);
  if(!prepare||!success(prepare->value,15000)){std::cerr<<"Ordinary-token isolated user-data preparation failed\n";return 12;}
  // A second prepare must refuse the existing root and preserve its marker.
  auto duplicate=start(limited->value,job.value,fs::path(std::wstring(module,len)),L"--prepare-user",work);
  DWORD duplicate_exit=0;
  if(!duplicate||WaitForSingleObject(duplicate->value,15000)!=WAIT_OBJECT_0||
     !GetExitCodeProcess(duplicate->value,&duplicate_exit)||duplicate_exit!=2)return 12;
  PWSTR roaming=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&roaming))||!roaming)return 12;
  const auto marker=fs::path(roaming)/L"HagemiIME"/L"Rime"/L"hosted-fixture.txt";CoTaskMemFree(roaming);
  {std::ifstream f(marker,std::ios::binary);
    const std::string content{std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};
    if(!f.is_open()||content!="owned-hosted-fixture")return 12;}
  std::cout<<"Existing ordinary-user product directory refused with sentinel preserved PASS\n";
  auto deployer=start(limited->value,job.value,deploy,L"/deploy",runtime);
  if(!deployer){std::cerr<<"Actual deployer launch failed\n";return 12;}
  if(!success(deployer->value,90000)){
    DWORD code=0;if(GetExitCodeProcess(deployer->value,&code))std::cerr<<"Actual deployer exit="<<code<<"\n";
    return 12;
  }
  child=start(limited->value,job.value,server,L"",runtime);
  if(!child)return 13;
  }
  bool ready=false;
  for(unsigned i=0;i<360;++i){
    if(WaitForSingleObject(child->value,0)!=WAIT_TIMEOUT)return 14;
    DWORD error=0;const auto identity=pipe_identity(pipe,GetProcessId(child->value),&error);
    if(i%20==0)std::cerr<<"Pipe readiness state="<<static_cast<int>(identity)<<" Win32="<<error<<" attempt="<<i<<"\n";
    if(identity==PipeIdentity::foreign){std::cerr<<"Foreign product pipe rejected\n";return 15;}
    if(identity==PipeIdentity::owned){ready=true;break;}
    Sleep(250);
  }
  if(!ready){std::cerr<<"Owned pipe did not become available\n";diagnose_owned_server(child->value);return 15;}
  Sleep(1500);
  std::cout<<"Actual installed server token verified medium/non-admin; owned product pipe PID "<<GetProcessId(child->value)<<" ready\n";
  const auto trace=work/L"hagemi_installed_offline.trace";
  if(GetFileAttributesW(trace.c_str())!=INVALID_FILE_ATTRIBUTES||GetLastError()!=ERROR_FILE_NOT_FOUND)return 16;
  auto smoke=start(limited->value,job.value,host,L"--installed-offline-smoke",work);
  const bool smoke_ok=smoke&&success(smoke->value,60000);
  if(!smoke_ok){DWORD exit=0;if(smoke&&GetExitCodeProcess(smoke->value,&exit))std::cerr<<"Offline host exit="<<exit<<"\n";}
  std::ifstream transcript(trace,std::ios::binary);
  const std::string evidence{std::istreambuf_iterator<char>(transcript),std::istreambuf_iterator<char>()};
  if(transcript.is_open()&&evidence.size()<=32768)std::cout<<evidence;
  if(!smoke_ok||!transcript.is_open()||evidence.size()>32768||
     evidence.find("Actual installed offline TSF two native text commits, medium non-elevated token, no fixture AI PASS")==std::string::npos)return 16;
  // Never send /q to a name that could be replaced by a different server.
  // The disposable test stops only the processes in its owned job.
  if(pipe_identity(pipe,GetProcessId(child->value))!=PipeIdentity::owned||
     !TerminateJobObject(job.value,0)||!success(child->value,15000))return 17;
  std::cout<<"Actual installed server ordinary-token offline synthetic TSF input and owned termination PASS\n";
  return 0;
}
