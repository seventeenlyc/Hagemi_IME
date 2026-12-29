#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <memory>
#include <optional>
#include <vector>
#ifdef HAGEMI_RUNTIME_GATE_TEST_ONLY
#include <cstdio>
#endif
#include "../installer_root/windows_protected_root.hpp"

namespace hagemi::runtime_gate {
// Cooperation within one Windows profile, not an isolation boundary against
// the same user. Never remove or truncate the persistent lock-file name.
// No inherited lock, token, environment variable, PID or metadata may bypass
// the actual lease. All processes touching the Rime profile must participate
// before this can protect production runtime.
enum class Role { maintenance, service };
enum class Result { acquired, busy, unavailable };
namespace detail {
inline void fixture_diagnostic(const char* stage) noexcept {
#ifdef HAGEMI_RUNTIME_GATE_TEST_ONLY
  const auto error=GetLastError();
  std::fprintf(stderr,"gate fixture: %s (Win32 last-error %lu; validation failures may not set it)\n",
    stage,static_cast<unsigned long>(error));
#else
  (void)stage;
#endif
}
using installer_root::detail::Handle;
using installer_root::detail::Path;
using installer_root::detail::canonical_handle;
using installer_root::detail::safe_absolute;
inline bool medium_integrity() noexcept {
  HANDLE raw=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw))return false;
  Handle token(raw);
  TOKEN_ELEVATION elevation{};DWORD n=0;
  if(!GetTokenInformation(token.value,TokenElevation,&elevation,sizeof(elevation),&n)||
      n!=sizeof(elevation)||elevation.TokenIsElevated)return false;
  alignas(void*) BYTE buf[256]{};
  if(!GetTokenInformation(token.value,TokenIntegrityLevel,buf,sizeof(buf),&n))return false;
  const auto* label=reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buf);
  if(!IsValidSid(label->Label.Sid))return false;
  const auto count=*GetSidSubAuthorityCount(label->Label.Sid);
  return count&&*GetSidSubAuthority(label->Label.Sid,count-1)==SECURITY_MANDATORY_MEDIUM_RID;
}
inline Result lock_byte(HANDLE handle,DWORD offset,bool exclusive) noexcept {
  OVERLAPPED region{};region.Offset=offset;
  if(LockFileEx(handle,LOCKFILE_FAIL_IMMEDIATELY|(exclusive?LOCKFILE_EXCLUSIVE_LOCK:0),0,1,0,&region))
    return Result::acquired;
  // Only a genuine conflicting region is retryable. A synchronous handle
  // and FAIL_IMMEDIATELY mean that no pending operation is expected.
  return GetLastError()==ERROR_LOCK_VIOLATION?Result::busy:Result::unavailable;
}
inline bool unlock_byte(HANDLE handle,DWORD offset) noexcept {
  OVERLAPPED region{};region.Offset=offset;
  return UnlockFileEx(handle,0,1,0,&region)!=FALSE;
}
}
class Gate final {
 public:
  Gate(const Gate&)=delete;
  Gate& operator=(const Gate&)=delete;
  Gate(Gate&&)=delete;
  Gate& operator=(Gate&&)=delete;
  ~Gate(){if(file_.valid())release();close();}

  static std::unique_ptr<Gate> open_current_user() noexcept {
    if(!detail::medium_integrity())return {};
    PWSTR raw=nullptr;
    if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&raw))||!raw){
      if(raw)CoTaskMemFree(raw);return {};
    }
    try {
      const detail::Path folder(raw);CoTaskMemFree(raw);raw=nullptr;
      return open_beneath(folder);
    }catch(...){if(raw)CoTaskMemFree(raw);return {};}
  }
  // Compatibility for the existing hosted synthetic Weasel smoke.
  // It can only address the fixed workspace output fixture, never the
  // ordinary Windows profile or an installed generation. No caller path.
  static std::optional<detail::Path> hosted_smoke_root() noexcept {
    try{
      const auto matches=[](const wchar_t* key,const wchar_t* expected){
        wchar_t value[128]{};const DWORD n=GetEnvironmentVariableW(key,value,128);
        return n&&n<128&&wcscmp(value,expected)==0;
      };
      if(!matches(L"HAGEMI_SYNTHETIC_E2E",L"1")||
         !matches(L"GITHUB_ACTIONS",L"true")||
         !matches(L"RUNNER_ENVIRONMENT",L"github-hosted")||
         !matches(L"GITHUB_REPOSITORY",L"seventeenlyc/Hagemi_IME"))return std::nullopt;
      wchar_t exe[32768]{},workspace[32768]{};
      const DWORD e=GetModuleFileNameW(nullptr,exe,32768),
        w=GetEnvironmentVariableW(L"GITHUB_WORKSPACE",workspace,32768);
      if(!e||e>=32768||!w||w>=32768)return std::nullopt;
      const detail::Path image(exe),base(workspace);
      const auto output=base/L"vendor"/L"weasel"/L"output";
      if(!detail::safe_absolute(output)||
         !installer_root::detail::equal_name(image.wstring(),(output/L"WeaselServer.exe").wstring()))
        return std::nullopt;
      return output/L"hagemi-test-user";
    }catch(...){return std::nullopt;}
  }
  static std::unique_ptr<Gate> open_hosted_smoke() noexcept {
    try{const auto root=hosted_smoke_root();return root?open_beneath(*root):nullptr;}
    catch(...){return {};}
  }
#ifdef HAGEMI_RUNTIME_GATE_TEST_ONLY
  // Explicit compile-time fixture, never an application entry parameter.
  static std::unique_ptr<Gate> open_isolated_fixture(const detail::Path& root) noexcept {
    try{return open_beneath(root);}catch(...){return {};}
  }
#endif
  // Byte 0 = admission. Byte 1 = real resource. A service also takes
  // exclusive Byte 1 for now: concurrent Rime access across sessions is not
  // established. Maintenance conflicts with service for the entire resource
  // lifetime, not merely a startup probe. Every attempt is nonblocking.
  Result try_acquire(Role role) noexcept {
    if(!file_.valid()||admission_||resource_)return Result::unavailable;
    const bool writer=role==Role::maintenance;
    auto status=detail::lock_byte(file_.value,0,writer);
    if(status!=Result::acquired)return status;
    admission_=true;maintenance_admission_=writer;
    status=detail::lock_byte(file_.value,1,true);
    if(status!=Result::acquired){
      if(!release_admission())return Result::unavailable;
      return status;
    }
    resource_=true;
    if(!writer&&!release_admission())return Result::unavailable;
    return Result::acquired;
  }
  // Maintenance first closes admission and then asks only the verified
  // service in this session to quiesce. While the resource is unavailable,
  // no caller may touch Rime. Admission stays closed until explicit release,
  // preventing a new service from racing the finalization/acquisition gap.
  Result begin_maintenance_admission() noexcept {
    if(!file_.valid()||admission_||resource_)return Result::unavailable;
    const auto status=detail::lock_byte(file_.value,0,true);
    if(status==Result::acquired){admission_=true;maintenance_admission_=true;}
    return status;
  }
  Result try_maintenance_resource() noexcept {
    if(!file_.valid()||!admission_||!maintenance_admission_||resource_)
      return Result::unavailable;
    const auto status=detail::lock_byte(file_.value,1,true);
    if(status==Result::acquired)resource_=true;
    return status;
  }
  // Existence of an admission lock alone never grants authority to write.
  bool owns_resource_for(const detail::Path& rime) const noexcept {
    try{return file_.valid()&&resource_&&
      installer_root::detail::equal_name(rime.wstring(),(product_/L"Rime").wstring());}
    catch(...){return false;}
  }
  // A maintenance owner holds both bytes; bind native writes to the same
  // product profile whose lock file is held.
  bool owns_maintenance_for(const detail::Path& rime) const noexcept {
    try{return file_.valid()&&admission_&&maintenance_admission_&&resource_&&
      installer_root::detail::equal_name(rime.wstring(),(product_/L"Rime").wstring());}
    catch(...){return false;}
  }
  bool release() noexcept {
    if(!file_.valid())return false;
    if(resource_){
      if(!detail::unlock_byte(file_.value,1)){close();return false;}
      resource_=false;
    }
    return release_admission();
  }
 private:
  Gate():file_(INVALID_HANDLE_VALUE){}
  static std::unique_ptr<Gate> open_beneath(const detail::Path& root){
    if(!detail::safe_absolute(root)){detail::fixture_diagnostic("root shape");return {};}
    std::unique_ptr<Gate> result(new Gate);
    auto current=root.root_path();
    for(const auto& part:root.relative_path()){
      current/=part;if(!result->hold_dir(current))return {};
    }
    const auto product=root/L"HagemiIME";
    result->product_=product;
    if(!CreateDirectoryW(product.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS){detail::fixture_diagnostic("create product directory");return {};}
    if(!result->hold_dir(product))return {};
    const auto path=product/L".hagemi-runtime-gate-v1.lock";
    // No FILE_SHARE_DELETE: path stays attached to the live lock. No writes
    // to the lock file itself; ranges beyond EOF are legal on Windows.
    result->file_=detail::Handle(CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,
      FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    LARGE_INTEGER size{};
    if(!result->file_.valid()){detail::fixture_diagnostic("open lock file");return {};}
    if(!detail::canonical_handle(result->file_.value,path,false)){detail::fixture_diagnostic("canonical lock file");return {};}
    if(!GetFileSizeEx(result->file_.value,&size)||size.QuadPart!=0){detail::fixture_diagnostic("lock file size");return {};}
    return result;
  }
  bool hold_dir(const detail::Path& path){
    detail::Handle h(CreateFileW(path.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
      nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
    if(!h.valid()){detail::fixture_diagnostic("open directory");return false;}
    if(!detail::canonical_handle(h.value,path,true)){detail::fixture_diagnostic("canonical directory");return false;}
    parents_.push_back(std::move(h));return true;
  }
  bool release_admission() noexcept {
    if(admission_){
      if(!detail::unlock_byte(file_.value,0)){close();return false;}
      admission_=false;maintenance_admission_=false;
    }
    return true;
  }
  void close() noexcept {
    // CloseHandle releases residual OS locks even when explicit unlock fails.
    file_=detail::Handle(INVALID_HANDLE_VALUE);resource_=false;admission_=false;maintenance_admission_=false;
  }
  detail::Path product_;
  std::vector<detail::Handle> parents_;
  detail::Handle file_;
  bool admission_=false,resource_=false,maintenance_admission_=false;
};
} // namespace hagemi::runtime_gate
#endif
