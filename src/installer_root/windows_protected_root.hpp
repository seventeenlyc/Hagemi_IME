#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <array>
#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hagemi::installer_root {
// Read-only prerequisite for an elevated product installer. Not authorization
// to register or mutate anything: the caller must bind the official product
// root, product lock, verified payload bytes and journal before any mutation.
// Privileged administrators/SYSTEM are trusted; hostile privileged changes
// and crash recovery are outside this guard's contract.
namespace detail {
using Path = std::filesystem::path;
struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  explicit Handle(HANDLE h) noexcept : value(h) {}
  ~Handle() { if(valid()) CloseHandle(value); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  Handle(Handle&& other) noexcept : value(std::exchange(other.value,INVALID_HANDLE_VALUE)) {}
  Handle& operator=(Handle&& other) noexcept {
    if(this!=&other) { if(valid()) CloseHandle(value); value=std::exchange(other.value,INVALID_HANDLE_VALUE); }
    return *this;
  }
  bool valid() const noexcept { return value!=INVALID_HANDLE_VALUE; }
};
struct SecurityMemory {
  PSECURITY_DESCRIPTOR value=nullptr;
  ~SecurityMemory(){ if(value) LocalFree(value); }
  SecurityMemory()=default;
  SecurityMemory(const SecurityMemory&)=delete;
  SecurityMemory& operator=(const SecurityMemory&)=delete;
};
inline bool equal_name(std::wstring_view a,std::wstring_view b) noexcept {
  if(a.size()>32767u||b.size()>32767u) return false;
  return CompareStringOrdinal(a.data(),static_cast<int>(a.size()),
                              b.data(),static_cast<int>(b.size()),TRUE)==CSTR_EQUAL;
}
inline bool safe_component(const std::wstring& component) {
  if(component.empty()||component.size()>255||component.front()==L' '||
     component.back()==L' '||component.back()==L'.') return false;
  for(wchar_t ch:component)
    if(ch<32||std::wstring_view(L"<>:\"/\\|?*").find(ch)!=std::wstring_view::npos) return false;
  auto stem=component.substr(0,component.find(L'.'));
  while(!stem.empty()&&stem.back()==L' ') stem.pop_back();
  for(const wchar_t* reserved:{L"CON",L"PRN",L"AUX",L"NUL",L"CONIN$",L"CONOUT$"})
    if(equal_name(stem,reserved)) return false;
  if(stem.size()==4&&(equal_name(stem.substr(0,3),L"COM")||equal_name(stem.substr(0,3),L"LPT"))) {
    const wchar_t n=stem[3];
    if((n>=L'0'&&n<=L'9')||n==L'\u00b9'||n==L'\u00b2'||n==L'\u00b3') return false;
  }
  return true;
}
inline bool safe_absolute(const Path& root) {
  const auto drive=root.root_name().wstring();
  if(!root.is_absolute()||!root.has_relative_path()||drive.size()!=2||drive[1]!=L':'||
      !((drive[0]>=L'A'&&drive[0]<=L'Z')||(drive[0]>=L'a'&&drive[0]<=L'z'))||
      root.wstring().find(L'/')!=std::wstring::npos) return false;
  for(const auto& part:root.relative_path()) if(!safe_component(part.wstring())) return false;
  return GetDriveTypeW(root.root_path().c_str())==DRIVE_FIXED;
}
inline bool safe_relative(const Path& relative) {
  if(relative.empty()||relative.has_root_path()||relative.wstring().find(L'/')!=std::wstring::npos)
    return false;
  for(const auto& part:relative) if(!safe_component(part.wstring())) return false;
  return true;
}
inline bool trusted_sid(PSID sid) noexcept {
  if(!sid||!IsValidSid(sid)) return false;
  alignas(DWORD) std::array<BYTE,SECURITY_MAX_SID_SIZE> buffer{};
  for(const auto kind:{WinLocalSystemSid,WinBuiltinAdministratorsSid}) {
    DWORD size=static_cast<DWORD>(buffer.size());
    if(!CreateWellKnownSid(kind,nullptr,buffer.data(),&size)) return false;
    if(EqualSid(sid,buffer.data())) return true;
  }
  return false;
}
inline bool protected_security(HANDLE file,bool require_protected_dacl) noexcept {
  PSID owner=nullptr;
  PACL dacl=nullptr;
  SecurityMemory descriptor;
  if(GetSecurityInfo(file,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
                     &owner,nullptr,&dacl,nullptr,&descriptor.value)!=ERROR_SUCCESS||
     !descriptor.value||!IsValidSecurityDescriptor(descriptor.value)||!trusted_sid(owner)||
     !dacl||!IsValidAcl(dacl)||!dacl->AceCount) return false;
  SECURITY_DESCRIPTOR_CONTROL control{};
  DWORD revision=0;
  if(!GetSecurityDescriptorControl(descriptor.value,&control,&revision)||
       !(control&SE_DACL_PRESENT)||(require_protected_dacl&&!(control&SE_DACL_PROTECTED)))
    return false;
  // For any untrusted principal, permit only explicitly read/execute rights.
  // Never treat an earlier DENY as compensating for a permissive later ALLOW.
  // Inherit-only grants are also checked: future descendants must be safe.
  constexpr ACCESS_MASK read_only=FILE_READ_DATA|FILE_READ_EA|FILE_EXECUTE|
      FILE_READ_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE|GENERIC_READ|GENERIC_EXECUTE;
  constexpr BYTE inheritance=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE|
      NO_PROPAGATE_INHERIT_ACE|INHERIT_ONLY_ACE|INHERITED_ACE;
  for(DWORD index=0;index<dacl->AceCount;++index) {
    void* raw=nullptr;
    if(!GetAce(dacl,index,&raw)||!raw) return false;
    const auto* header=static_cast<ACE_HEADER*>(raw);
    if((header->AceType!=ACCESS_ALLOWED_ACE_TYPE&&header->AceType!=ACCESS_DENIED_ACE_TYPE)||
       (header->AceFlags&~inheritance)||
       header->AceSize<offsetof(ACCESS_ALLOWED_ACE,SidStart)+8u) return false;
    const auto* ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);
    PSID sid=const_cast<DWORD*>(&ace->SidStart);
    const auto size=GetSidLengthRequired(*GetSidSubAuthorityCount(sid));
    if(size>header->AceSize-offsetof(ACCESS_ALLOWED_ACE,SidStart)||!IsValidSid(sid)) return false;
    if(header->AceType==ACCESS_ALLOWED_ACE_TYPE&&!trusted_sid(sid)&&(ace->Mask&~read_only))
      return false;
  }
  return true;
}
inline bool canonical_handle(HANDLE h,const Path& path,bool directory) {
  BY_HANDLE_FILE_INFORMATION info{};
  if(GetFileType(h)!=FILE_TYPE_DISK||!GetFileInformationByHandle(h,&info)||
     (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||
     ((info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0)!=directory||
     (!directory&&info.nNumberOfLinks!=1)) return false;
  std::array<wchar_t,32768> actual{};
  const auto n=GetFinalPathNameByHandleW(h,actual.data(),static_cast<DWORD>(actual.size()),
                                        FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
  return n>0&&n<actual.size()&&equal_name(std::wstring_view(actual.data(),n),L"\\\\?\\"+path.wstring());
}
inline std::optional<Handle> open_path(const Path& path,bool directory,bool inspect_acl,bool root_acl) {
  const DWORD access=directory?(FILE_READ_ATTRIBUTES|(inspect_acl?READ_CONTROL:0u)):GENERIC_READ;
  const DWORD share=directory?(FILE_SHARE_READ|FILE_SHARE_WRITE):FILE_SHARE_READ;
  Handle h(CreateFileW(path.c_str(),access,share,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT|(directory?FILE_FLAG_BACKUP_SEMANTICS:FILE_ATTRIBUTE_NORMAL),nullptr));
  if(!h.valid()||!canonical_handle(h.value,path,directory)||
     (inspect_acl&&!protected_security(h.value,root_acl))) return std::nullopt;
  return std::optional<Handle>(std::move(h));
}
} // namespace detail

class ProtectedRoot {
 public:
  ProtectedRoot(ProtectedRoot&&)=default;
  ProtectedRoot& operator=(ProtectedRoot&&)=default;
  ProtectedRoot(const ProtectedRoot&)=delete;
  ProtectedRoot& operator=(const ProtectedRoot&)=delete;

  static std::optional<ProtectedRoot> open(const std::filesystem::path& expected_root) noexcept {
    try {
      if(!detail::safe_absolute(expected_root)) return std::nullopt;
      ProtectedRoot result(expected_root);
      auto current=expected_root.root_path();
      for(const auto& part:expected_root.relative_path()) {
        current/=part;
        const bool final=current==expected_root;
        auto h=detail::open_path(current,true,final,final);
        if(!h) return std::nullopt;
        result.held_.push_back(std::move(*h));
      }
      return std::optional<ProtectedRoot>(std::move(result));
    } catch(...) { return std::nullopt; }
  }

  // Only a guard still holding the canonical directory conveys a path.
  const std::filesystem::path* held_root_path()const noexcept {
    return !held_.empty()&&held_.front().valid()?&root_:nullptr;
  }

  // Borrowed handle remains valid while this guard is alive. No path reopen
  // is needed for subsequent payload digest checking. Does not claim that
  // the content is genuine or permitted to be loaded/registered.
  std::optional<HANDLE> hold_payload(const std::filesystem::path& relative) noexcept {
    try {
      if(!detail::safe_relative(relative)||held_.empty()) return std::nullopt;
      auto current=root_;
      std::vector<detail::Handle> pending;
      for(const auto& part:relative) {
        current/=part;
        const bool file=current==root_/relative;
        auto h=detail::open_path(current,!file,true,false);
        if(!h) return std::nullopt;
        pending.push_back(std::move(*h));
      }
      if(pending.empty()) return std::nullopt;
      const auto handle=pending.back().value;
      held_.reserve(held_.size()+pending.size());
      for(auto& h:pending) held_.push_back(std::move(h));
      return handle;
    } catch(...) { return std::nullopt; }
  }
 private:
  explicit ProtectedRoot(std::filesystem::path path):root_(std::move(path)){}
  std::filesystem::path root_;
  std::vector<detail::Handle> held_;
};
} // namespace hagemi::installer_root
#endif

