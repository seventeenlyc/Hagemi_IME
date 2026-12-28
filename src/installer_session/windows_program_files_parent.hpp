#pragma once
#ifdef _WIN32
#include "../installer_root/windows_protected_root.hpp"
#include <shlobj.h>
#include <knownfolders.h>
#include <sddl.h>

namespace hagemi::installer_session {
namespace program_files_detail {
namespace fs=std::filesystem;
using namespace hagemi::installer_root::detail;
struct ShellPath {
  PWSTR value=nullptr;
  ~ShellPath(){CoTaskMemFree(value);}
  ShellPath()=default;
  ShellPath(const ShellPath&)=delete;
};
inline bool trusted_parent_sid(PSID sid) noexcept {
  if(trusted_sid(sid))return true;
  if(!sid||!IsValidSid(sid))return false;
  // Windows Modules Installer service SID. This special trust is limited
  // to the OS-maintained Program Files parent, never product payloads.
  PSID ti=nullptr;
  if(!ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",&ti))
    return false;
  const bool match=EqualSid(sid,ti)!=FALSE;LocalFree(ti);return match;
}
inline bool parent_descriptor(PSECURITY_DESCRIPTOR descriptor) noexcept {
  PSID owner=nullptr;PACL dacl=nullptr;BOOL present=FALSE,defaulted=FALSE;
  if(!descriptor||!IsValidSecurityDescriptor(descriptor)||
     !GetSecurityDescriptorOwner(descriptor,&owner,&defaulted)||!trusted_parent_sid(owner)||
     !GetSecurityDescriptorDacl(descriptor,&present,&dacl,&defaulted)||
     !present||!dacl||!IsValidAcl(dacl)||!dacl->AceCount)return false;
  // The system parent may have inheritable Creator Owner grants. They do
  // not grant rights on this directory. The product leaf is created with
  // an explicit protected DACL and is independently checked before use.
  // For the effective parent DACL, reject any untrusted write/delete/change
  // access, even if a preceding deny would ordinarily override it.
  constexpr ACCESS_MASK read_only=FILE_READ_DATA|FILE_READ_EA|FILE_EXECUTE|
      FILE_READ_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE|GENERIC_READ|GENERIC_EXECUTE;
  constexpr BYTE inheritance=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE|
      NO_PROPAGATE_INHERIT_ACE|INHERIT_ONLY_ACE|INHERITED_ACE;
  for(DWORD i=0;i<dacl->AceCount;++i){
    void* raw=nullptr;
    if(!GetAce(dacl,i,&raw)||!raw)return false;
    const auto* header=static_cast<const ACE_HEADER*>(raw);
    if((header->AceType!=ACCESS_ALLOWED_ACE_TYPE&&header->AceType!=ACCESS_DENIED_ACE_TYPE)||
       (header->AceFlags&~inheritance)||
       header->AceSize<offsetof(ACCESS_ALLOWED_ACE,SidStart)+8u)return false;
    const auto* ace=static_cast<const ACCESS_ALLOWED_ACE*>(raw);
    PSID sid=const_cast<DWORD*>(&ace->SidStart);
    const auto size=GetSidLengthRequired(*GetSidSubAuthorityCount(sid));
    if(size>header->AceSize-offsetof(ACCESS_ALLOWED_ACE,SidStart)||!IsValidSid(sid))return false;
    if(header->AceType==ACCESS_ALLOWED_ACE_TYPE&&!(header->AceFlags&INHERIT_ONLY_ACE)&&
       !trusted_parent_sid(sid)&&(ace->Mask&~read_only))return false;
  }
  return true;
}
inline bool parent_security(HANDLE h) noexcept {
  SecurityMemory sd;
  return GetSecurityInfo(h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
                         nullptr,nullptr,nullptr,nullptr,&sd.value)==ERROR_SUCCESS&&parent_descriptor(sd.value);
}
inline bool elevated_admin_token(HANDLE token) noexcept {
  TOKEN_ELEVATION elevation{};DWORD bytes=0;
  if(!token||token==INVALID_HANDLE_VALUE||
     !GetTokenInformation(token,TokenElevation,&elevation,sizeof(elevation),&bytes)||
     bytes!=sizeof(elevation)||!elevation.TokenIsElevated)return false;
  alignas(DWORD) std::array<BYTE,SECURITY_MAX_SID_SIZE> admin{};
  DWORD size=static_cast<DWORD>(admin.size());
  if(!CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,admin.data(),&size))return false;
  // CheckTokenMembership requires an impersonation token. Duplicating the
  // explicit process token does not impersonate the caller or change state.
  HANDLE raw=nullptr;
  if(!DuplicateTokenEx(token,TOKEN_QUERY,nullptr,SecurityIdentification,TokenImpersonation,&raw)||!raw)return false;
  Handle identity(raw);BOOL member=FALSE;
  return CheckTokenMembership(identity.value,admin.data(),&member)&&member;
}
inline bool elevated_installer() noexcept {
  // A process token alone cannot authorize effects under a thread's
  // impersonated identity. Refuse impersonation and unknown query failures.
  HANDLE thread=nullptr;
  if(OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&thread)){
    if(thread)CloseHandle(thread);
    return false;
  }
  if(GetLastError()!=ERROR_NO_TOKEN)return false;
  HANDLE raw=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,&raw)||!raw)return false;
  Handle token(raw);
  return elevated_admin_token(token.value);
}
inline bool native_amd64() noexcept {
#if defined(_M_X64) || defined(__x86_64__)
  USHORT process=0,native=0;
  return IsWow64Process2(GetCurrentProcess(),&process,&native)&&
         process==IMAGE_FILE_MACHINE_UNKNOWN&&native==IMAGE_FILE_MACHINE_AMD64;
#else
  return false;
#endif
}
} // namespace program_files_detail

// Read-only proof of the OS-selected x64 Program Files directory, including
// its effective parent permissions and canonical existing ancestors. No
// environment-variable override, caller-supplied root, directory creation or
// registry mutation is permitted here.
class ProgramFilesParent {
 public:
  ProgramFilesParent(const ProgramFilesParent&)=delete;
  ProgramFilesParent& operator=(const ProgramFilesParent&)=delete;
  ProgramFilesParent(ProgramFilesParent&&)=default;
  ProgramFilesParent& operator=(ProgramFilesParent&&)=default;
  const std::filesystem::path& path()const noexcept{return path_;}
  static std::optional<ProgramFilesParent> open() noexcept {
    try {
      using namespace program_files_detail;
      if(!native_amd64())return std::nullopt;
      ShellPath raw;
      if(FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64,0,nullptr,&raw.value))||!raw.value)return std::nullopt;
      fs::path path(raw.value);
      if(!safe_absolute(path))return std::nullopt;
      ProgramFilesParent result(path);
      auto current=path.root_path();
      for(const auto& part:path.relative_path()){
        current/=part;
        const DWORD access=FILE_READ_ATTRIBUTES|(current==path?READ_CONTROL:0u);
        Handle h(CreateFileW(current.c_str(),access,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                     FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
        if(!h.valid()||!canonical_handle(h.value,current,true)||
           (current==path&&!parent_security(h.value)))return std::nullopt;
        result.held_.push_back(std::move(h));
      }
      if(result.held_.empty())return std::nullopt;
      return std::optional<ProgramFilesParent>(std::move(result));
    }catch(...){return std::nullopt;}
  }
 private:
  explicit ProgramFilesParent(std::filesystem::path p):path_(std::move(p)){}
  std::filesystem::path path_;
  std::vector<hagemi::installer_root::detail::Handle> held_;
};
} // namespace hagemi::installer_session
#endif
