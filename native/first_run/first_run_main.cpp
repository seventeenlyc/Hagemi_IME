#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <algorithm>
#include <iostream>
#include "../HagemiRegistrationObserver.hpp"
#include "installer_session/windows_runtime_ready_guard.hpp"
#include "ordinary_runtime.hpp"
#include "installer_generation/curated_profile.hpp"
namespace session=hagemi::installer_session;
namespace reg=hagemi::installer_registration_native;
namespace fs=std::filesystem;
using first_run::Handle;
using first_run::UserTree;
constexpr wchar_t kExe[]=L"HagemiIME-FirstRun.exe";
// This candidate is not included in any existing 85/89 shipping resource profile.
// The protected readiness marker supplies the exact externally verified digest;
// requiring our own file in that held manifest avoids a circular self-hash.
bool exact_entry(const session::WindowsRuntimeReadyGuard& proof){
  const auto* active=proof.generation().held_root_path();
  const auto* digest=proof.generation().held_manifest_digest();
  if(!active||!digest||*digest!=proof.ready().manifest_digest)return false;
  const auto& files=proof.generation().manifest().files;
#ifdef HAGEMI_CURATED_FIRST_RUN
  if(!hagemi::installer_generation::curated_profile::exact_dictionary(files))return false;
#else
  if(files.size()!=91)return false; // legacy launcher generation contract
#endif
  for(const auto name:{"x64/HagemiIME-FirstRun.exe","x64/first_run/enable_installed_tip.ps1",
      "x64/first_run/initialize_rime_defaults.ps1","x64/first_run/ensure_user_tip.ps1",
      "x64/first_run/enable_user_tip_targeted.ps1","x64/first_run/user_tip_targeted_windows.ps1",
      "x64/WeaselServer.exe","x64/WeaselDeployer.exe"}){
    if(std::none_of(files.begin(),files.end(),[&](const auto& item){return item.path==name;}))return false;
  }
  wchar_t module[32768]{};const DWORD n=GetModuleFileNameW(nullptr,module,32768);
  if(!n||n>=32768)return false;
  return hagemi::installer_root::detail::equal_name(std::wstring_view(module,n),(*active/L"x64"/kExe).wstring());
}
struct SessionMutex{
  Handle handle;
  bool acquired=false;
  explicit SessionMutex(Handle&& h):handle(std::move(h)){}
  ~SessionMutex(){if(acquired)ReleaseMutex(handle.value);}
  SessionMutex(SessionMutex&& other)noexcept:handle(std::move(other.handle)),acquired(other.acquired){other.acquired=false;}
};
std::optional<std::wstring> mutex_name(bool global=false){
  HANDLE raw=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw))return std::nullopt;
  Handle token(raw);alignas(void*) BYTE data[256]{};DWORD n=0;
  if(!GetTokenInformation(token.value,TokenUser,data,sizeof(data),&n))return std::nullopt;
  const auto* user=reinterpret_cast<const TOKEN_USER*>(data);
  if(!IsValidSid(user->User.Sid))return std::nullopt;
  LPWSTR sid=nullptr;if(!ConvertSidToStringSidW(user->User.Sid,&sid))return std::nullopt;
  const auto name=std::wstring(global?L"Global\\HagemiIME-FirstRun-Profile-":L"Local\\HagemiIME-FirstRun-")+sid;LocalFree(sid);
  return name;
}
std::optional<SessionMutex> lock_first_run(bool global=false){
  auto name=mutex_name(global);if(!name)return std::nullopt;
  HANDLE raw=CreateMutexW(nullptr,FALSE,name->c_str());
  Handle mutex(raw?raw:INVALID_HANDLE_VALUE);if(!mutex.valid())return std::nullopt;
  SessionMutex lock(std::move(mutex));const auto wait=WaitForSingleObject(lock.handle.value,0);
  if(wait!=WAIT_OBJECT_0&&wait!=WAIT_ABANDONED)return std::nullopt;
  lock.acquired=true;return std::optional<SessionMutex>(std::move(lock));
}
// Prevent accidental standalone execution of the internal TIP script. A live
// ordinary entry holds this exact per-user/session mutex for its entire job.
// This is coordination, not an elevation or defense against the same user.
bool live_first_run(){
  auto name=mutex_name();if(!name)return false;
  HANDLE raw=OpenMutexW(SYNCHRONIZE|MUTEX_MODIFY_STATE,FALSE,name->c_str());
  Handle h(raw?raw:INVALID_HANDLE_VALUE);if(!h.valid())return false;
  const auto wait=WaitForSingleObject(h.value,0);
  if(wait==WAIT_TIMEOUT)return true;
  if(wait==WAIT_OBJECT_0||wait==WAIT_ABANDONED)ReleaseMutex(h.value);
  return false;
}
bool write_success_marker(std::string_view digest){
  PWSTR raw=nullptr;if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&raw))||!raw)return false;
  fs::path parent(raw);CoTaskMemFree(raw);if(!first_run::safe_absolute(parent))return false;
  UserTree t{parent,parent/L"HagemiIME",{}};
  auto current=parent.root_path();for(const auto& part:parent.relative_path()){
    current/=part;if(!first_run::hold_dir(t,current))return false;
  }
  if(!first_run::make_dir(t,t.rime))return false;
  const auto final=t.rime/L"first_run_state.json";
  if(!first_run::missing(final)&&!first_run::regular_file(final))return false;
  GUID id{};if(FAILED(CoCreateGuid(&id)))return false;
  wchar_t guid[40]{};if(!StringFromGUID2(id,guid,40))return false;
  const auto temp=t.rime/(std::wstring(L".first_run-")+guid+L".tmp");
  SYSTEMTIME now{};GetSystemTime(&now);char when[40]{};
  if(std::snprintf(when,sizeof(when),"%04u-%02u-%02uT%02u:%02u:%02uZ",unsigned(now.wYear),unsigned(now.wMonth),unsigned(now.wDay),unsigned(now.wHour),unsigned(now.wMinute),unsigned(now.wSecond))<=0)return false;
  std::string body="{\"schema_version\":1,\"manifest_sha256\":\""+std::string(digest)+"\",\"completed_at_utc\":\""+when+"\",\"status\":\"ready_at_check\"}\n";
  bool owned=false,flushed=false;
  {
    Handle file(CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!file.valid())return false;owned=true;
    DWORD written=0;flushed=WriteFile(file.value,body.data(),static_cast<DWORD>(body.size()),&written,nullptr)&&written==body.size()&&FlushFileBuffers(file.value);
  }
  if(flushed&&MoveFileExW(temp.c_str(),final.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return true;
  if(owned)DeleteFileW(temp.c_str());return false;
}
int wmain(int argc,wchar_t** argv){
  if(argc!=1&&!(argc==2&&std::wstring_view(argv[1])==L"--registration-proof"))return 2;
  if(!session::program_files_detail::native_amd64()||!session::runtime_guard_detail::ordinary_medium())return 3;
  auto proof=session::WindowsRuntimeReadyGuard::open();if(!proof||!exact_entry(*proof))return 51;
  const auto active=*proof->generation().held_root_path();
  if(FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)))return 53;
  struct Uninit{~Uninit(){CoUninitialize();}} uninit;
  reg::WindowsRegistrationObserver registration(active);
  const auto verified=[&](){return registration.inspect_first_run()!=reg::WindowsRegistrationObserver::FirstRunRegistration::unknown;};
  if(!verified())return 54;
  if(argc==2)return live_first_run()?0:56; // Read-only child check while entry is live.
  auto profile_lock=lock_first_run(true);if(!profile_lock)return 55;
  auto lock=lock_first_run();if(!lock)return 55;
  auto name=first_run::pipe_name();if(!name)return 62;
  const auto server=active/L"x64"/L"WeaselServer.exe";
  const auto initial=first_run::pipe_state(*name,0,server);
  if(initial==first_run::Pipe::foreign||initial==first_run::Pipe::busy)return 63;
  std::optional<UserTree> t;
  if(initial==first_run::Pipe::absent){
    auto gate=hagemi::runtime_gate::Gate::open_current_user();if(!gate)return 61;
    if(gate->try_acquire(hagemi::runtime_gate::Role::maintenance)!=hagemi::runtime_gate::Result::acquired)return 55;
    t=first_run::user_tree(true);if(!t)return 61;
    if(!first_run::deploy_preflight(active,*t,*name)||!first_run::seed_defaults_locked(*t,*gate))return 64;
    if(!gate->release())return 64;
    gate.reset();
    if(!first_run::deploy_after_seed(active,*t,*name))return 64;
  }else{
    t=first_run::user_tree(false);if(!t)return 61;
    if(!first_run::configs_present(*t)||!first_run::build_present(*t)){
    // Do not deploy against a running service or attempt to terminate it.
    return 65;
    }
  }
  if(!verified()||!first_run::enable_tip(active)||!verified())return 66;
  // Reuse a verified same-user/same-session server. If absent, start exactly
  // once and keep own failure-cleanup Job until all preconditions are met.
  auto state=first_run::pipe_state(*name,0,server);
  std::optional<first_run::OwnedServer> started;
  if(state==first_run::Pipe::absent){
    started=first_run::launch_server(active,*name);if(!started)return 67;
  }else if(state!=first_run::Pipe::owned)return 68;
  if(!verified()||!first_run::build_present(*t)||!first_run::actual_service_ready(*name,started?started->pid:0,server))return 69;
  if(started&&!first_run::release_running(*started))return 70;
  // On failure writing this advisory marker, reuse the already-running exact
  // service on retry. The marker is never accepted as readiness authority.
  if(!write_success_marker(proof->ready().manifest_digest))return 71;
  return 0;
}
