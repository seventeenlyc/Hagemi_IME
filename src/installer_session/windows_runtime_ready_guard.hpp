#pragma once
#ifdef _WIN32
#include "runtime_ready.hpp"
#include "windows_program_files_parent.hpp"
#include "../installer_generation/windows_verify_generation.hpp"
#include <windows.h>
#include <array>
#include <filesystem>
#include <optional>
#include <utility>

namespace hagemi::installer_session {
namespace runtime_guard_detail {
using hagemi::installer_root::detail::Handle;
inline bool ordinary_medium() noexcept {
  HANDLE thread=nullptr;
  if(OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&thread)){
    if(thread)CloseHandle(thread);
    return false;
  }
  if(GetLastError()!=ERROR_NO_TOKEN)return false;
  HANDLE raw=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,&raw)||!raw)return false;
  Handle token(raw);
  TOKEN_ELEVATION elevated{};DWORD got=0;
  if(!GetTokenInformation(raw,TokenElevation,&elevated,sizeof(elevated),&got)||
     got!=sizeof(elevated)||elevated.TokenIsElevated)return false;
  alignas(void*) BYTE data[256]{};
  if(!GetTokenInformation(raw,TokenIntegrityLevel,data,sizeof(data),&got)||
     got<sizeof(TOKEN_MANDATORY_LABEL)||got>sizeof(data))return false;
  const auto label=reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(data);
  if(!IsValidSid(label->Label.Sid))return false;
  const auto n=*GetSidSubAuthorityCount(label->Label.Sid);
  if(!n)return false;
  const auto rid=*GetSidSubAuthority(label->Label.Sid,n-1);
  if(rid<SECURITY_MANDATORY_MEDIUM_RID||rid>=SECURITY_MANDATORY_HIGH_RID)return false;
  alignas(DWORD) BYTE sid[SECURITY_MAX_SID_SIZE]{};
  DWORD bytes=sizeof(sid);HANDLE duplicate=nullptr;
  if(!CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,sid,&bytes)||
     !DuplicateTokenEx(raw,TOKEN_QUERY,nullptr,SecurityIdentification,TokenImpersonation,&duplicate))return false;
  Handle identity(duplicate);BOOL admin=TRUE;
  return CheckTokenMembership(identity.value,sid,&admin)&&!admin;
}
// The marker ACL is intentionally stricter than a general protected file.
 // Exact explicit allow ACEs: System/admin full, Builtin Users read only.
 // This rejects an otherwise protected but administrator-only marker.
inline bool exact_marker_acl(HANDLE file) noexcept {
  using namespace hagemi::installer_root::detail;
  if(!protected_security(file,true))return false;
  SecurityMemory descriptor;
  PACL acl=nullptr;
  if(GetSecurityInfo(file,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,
      &acl,nullptr,&descriptor.value)!=ERROR_SUCCESS||!acl||acl->AceCount!=3)return false;
  bool system=false,admins=false,users=false;
  GENERIC_MAPPING mapping{FILE_GENERIC_READ,FILE_GENERIC_WRITE,FILE_GENERIC_EXECUTE,FILE_ALL_ACCESS};
  for(DWORD i=0;i<acl->AceCount;++i){
    void* raw=nullptr;
    if(!GetAce(acl,i,&raw)||!raw)return false;
    const auto* ace=static_cast<const ACCESS_ALLOWED_ACE*>(raw);
    if(ace->Header.AceType!=ACCESS_ALLOWED_ACE_TYPE||ace->Header.AceFlags!=0)return false;
    PSID sid=const_cast<DWORD*>(&ace->SidStart);
    if(!IsValidSid(sid))return false;
    DWORD mask=ace->Mask;MapGenericMask(&mask,&mapping);
    if(IsWellKnownSid(sid,WinLocalSystemSid)&&!system&&mask==FILE_ALL_ACCESS)system=true;
    else if(IsWellKnownSid(sid,WinBuiltinAdministratorsSid)&&!admins&&mask==FILE_ALL_ACCESS)admins=true;
    else if(IsWellKnownSid(sid,WinBuiltinUsersSid)&&!users&&mask==FILE_GENERIC_READ)users=true;
    else return false;
  }
  return system&&admins&&users;
}
inline std::optional<runtime_ready::Ready> read_ready(HANDLE file) {
  if(!file||file==INVALID_HANDLE_VALUE||GetFileType(file)!=FILE_TYPE_DISK||
     !exact_marker_acl(file))return std::nullopt;
  BY_HANDLE_FILE_INFORMATION info{};
  if(!GetFileInformationByHandle(file,&info)||info.nNumberOfLinks!=1||
     (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))||
     info.nFileSizeHigh||info.nFileSizeLow!=runtime_ready::kSize)return std::nullopt;
  std::array<char,runtime_ready::kSize> bytes{};DWORD got=0;
  if(!ReadFile(file,bytes.data(),static_cast<DWORD>(bytes.size()),&got,nullptr)||
     got!=bytes.size())return std::nullopt;
  return runtime_ready::decode(std::string_view(bytes.data(),bytes.size()));
}
} // namespace runtime_guard_detail

// Ordinary read-only readiness guard. It does not activate TIPs or start any
// process. The privileged transaction must first atomically invalidate the
// marker while holding its lease, and abort *before effects* if invalidation
// cannot obtain delete access. The held marker and active generation deny
// write/delete sharing and therefore retain their identities until this guard
// is released. This is not the privileged installer lease.
class WindowsRuntimeReadyGuard {
 public:
  WindowsRuntimeReadyGuard(WindowsRuntimeReadyGuard&&)=default;
  WindowsRuntimeReadyGuard& operator=(WindowsRuntimeReadyGuard&&)=default;
  WindowsRuntimeReadyGuard(const WindowsRuntimeReadyGuard&)=delete;
  WindowsRuntimeReadyGuard& operator=(const WindowsRuntimeReadyGuard&)=delete;
  const hagemi::installer_generation::VerifiedGeneration& generation()const noexcept{return generation_;}
  const runtime_ready::Ready& ready()const noexcept{return ready_;}
  static std::optional<WindowsRuntimeReadyGuard> open() noexcept {
    try{
      if(!runtime_guard_detail::ordinary_medium())return std::nullopt;
      auto parent=ProgramFilesParent::open();if(!parent)return std::nullopt;
      const auto root_path=parent->path()/L"HagemiIME";
      auto root=hagemi::installer_root::ProtectedRoot::open(root_path);if(!root)return std::nullopt;
      const DWORD attrs=GetFileAttributesW((root_path/L"runtime-ready.v1.tmp").c_str());
      if(attrs!=INVALID_FILE_ATTRIBUTES||GetLastError()!=ERROR_FILE_NOT_FOUND)return std::nullopt;
      const auto file=root->hold_payload(L"runtime-ready.v1");if(!file)return std::nullopt;
      auto ready=runtime_guard_detail::read_ready(*file);if(!ready)return std::nullopt;
      auto generation=hagemi::installer_generation::VerifiedGeneration::open(
        root_path/L"active",ready->manifest_digest);
      if(!generation||!generation->held_manifest_digest()||
         !runtime_ready::matches(*ready,*generation->held_manifest_digest()))return std::nullopt;
      // Generation proof does not validate current-user COM/TIP registry. The
      // caller must independently check exact registration before any first-run effect.
      return WindowsRuntimeReadyGuard(std::move(*parent),std::move(*root),
        std::move(*generation),std::move(*ready));
    }catch(...){return std::nullopt;}
  }
 private:
  WindowsRuntimeReadyGuard(ProgramFilesParent&& parent,hagemi::installer_root::ProtectedRoot&& root,
       hagemi::installer_generation::VerifiedGeneration&& generation,runtime_ready::Ready&& ready)
       :parent_(std::move(parent)),root_(std::move(root)),generation_(std::move(generation)),ready_(std::move(ready)){}
  ProgramFilesParent parent_;
  hagemi::installer_root::ProtectedRoot root_;
  hagemi::installer_generation::VerifiedGeneration generation_;
  runtime_ready::Ready ready_;
};
} // namespace hagemi::installer_session
#endif
