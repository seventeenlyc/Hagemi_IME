#pragma once
#ifdef _WIN32
#include "windows_runtime_ready_guard.hpp"
#include "../installer_root/windows_install_lease.hpp"
#include <sddl.h>

namespace hagemi::installer_session::runtime_ready_store {
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::canonical_handle;
using hagemi::installer_root::detail::SecurityMemory;
namespace fs=std::filesystem;

// All calls are fixed to the product root held by the existing exclusive
// installer lease. This store neither acquires a second lease nor reads/writes
// the private installer journal. The coordinator must supply an independently
// verified active digest/terminal snapshot and stop before effects if these
// operations return false. No arbitrary caller path or user profile access.
inline bool temporary_absent(const fs::path& root) noexcept {
  try {
    const DWORD attrs=GetFileAttributesW((root/L"runtime-ready.v1.tmp").c_str());
    return attrs==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
  }catch(...){return false;}
}
inline runtime_ready::Readback read(const InstallLease& lease) {
  using namespace runtime_ready;
  const auto* root=lease.held_root_path();
  if(!root||!temporary_absent(*root))return {ReadState::blocked,std::nullopt};
  const auto path=*root/L"runtime-ready.v1";
  Handle h(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
       FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  if(!h.valid())return GetLastError()==ERROR_FILE_NOT_FOUND ?
    Readback{ReadState::absent,std::nullopt} : Readback{ReadState::blocked,std::nullopt};
  if(!canonical_handle(h.value,path,false))return {ReadState::blocked,std::nullopt};
  auto value=runtime_guard_detail::read_ready(h.value);
  return value?Readback{ReadState::present,std::move(value)}:Readback{ReadState::blocked,std::nullopt};
}

// If an ordinary launcher holds the ready file (FILE_SHARE_READ only), the
// DELETE open below fails. Do not wait or continue into transaction effects.
inline bool invalidate(const InstallLease& lease,const std::optional<std::string>& trusted_active) noexcept {
  try {
    using namespace runtime_ready;
    const auto* root=lease.held_root_path();
    if(!root||!temporary_absent(*root)||!trusted_active||(*trusted_active!="-"&&
       !hagemi::install_journal::hex_id(*trusted_active,64)))return false;
    const auto path=*root/L"runtime-ready.v1";
    Handle h(CreateFileW(path.c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!h.valid()) {
      if(GetLastError()!=ERROR_FILE_NOT_FOUND)return false;
      return before_mutation({ReadState::absent,std::nullopt},trusted_active)==Invalidation::already_absent;
    }
    if(!canonical_handle(h.value,path,false))return false;
    auto value=runtime_guard_detail::read_ready(h.value);
    if(!value||before_mutation({ReadState::present,value},trusted_active)!=Invalidation::remove_matching)return false;
    FILE_DISPOSITION_INFO disposition{};disposition.DeleteFile=TRUE;
    if(!SetFileInformationByHandle(h.value,FileDispositionInfo,&disposition,sizeof(disposition)))return false;
    h=Handle{INVALID_HANDLE_VALUE};
    const auto after=read(lease);
    return after.state==ReadState::absent&&!after.record;
  }catch(...){return false;}
}

inline bool publish(const InstallLease& lease,const hagemi::install_journal::Record& terminal,
     const std::optional<hagemi::install_journal::DigestSnapshot>& observed) noexcept {
  try {
    using namespace runtime_ready;
    const auto* root=lease.held_root_path();
    if(!root)return false;
    const auto desired=desired_after_terminal(terminal,observed);
    if(desired.kind==DesiredKind::blocked)return false;
    const auto current=read(lease);
    if(desired.kind==DesiredKind::absent)return current.state==ReadState::absent&&!current.record;
    if(!desired.record)return false;
    if(current.state==ReadState::present)
      return current.record&&matches(*current.record,desired.record->manifest_digest);
    if(current.state!=ReadState::absent||current.record)return false;
    const auto bytes=encode(*desired.record);
    if(!bytes)return false;
    const auto tmp=*root/L"runtime-ready.v1.tmp", final=*root/L"runtime-ready.v1";
    SecurityMemory sd;
    // Explicit protected DACL. Ordinary users may read the small projection;
    // the actual transaction journal/lease remain private.
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(
       L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)",SDDL_REVISION_1,&sd.value,nullptr))return false;
    SECURITY_ATTRIBUTES sa{static_cast<DWORD>(sizeof(sa)),sd.value,FALSE};
    Handle file(CreateFileW(tmp.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,&sa,CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file.valid())return false; // unknown/stale temp -- do not overwrite
    // The temporary file is ours by CREATE_NEW and remains exclusively held.
    auto fail_owned=[&](){
      FILE_DISPOSITION_INFO d{};d.DeleteFile=TRUE;
      (void)SetFileInformationByHandle(file.value,FileDispositionInfo,&d,sizeof(d));
      return false;
    };
    if(!canonical_handle(file.value,tmp,false)||
       !hagemi::installer_root::detail::protected_security(file.value,true))return fail_owned();
    DWORD written=0;
    if(!WriteFile(file.value,bytes->data(),static_cast<DWORD>(bytes->size()),&written,nullptr)||
       written!=bytes->size()||!FlushFileBuffers(file.value))return fail_owned();
    LARGE_INTEGER zero{};
    if(!SetFilePointerEx(file.value,zero,nullptr,FILE_BEGIN))return fail_owned();
    auto verified=runtime_guard_detail::read_ready(file.value);
    if(!verified||!matches(*verified,desired.record->manifest_digest))return fail_owned();
    // Close the temporary exclusive handle. The root is ACL protected and
    // still exclusively leased; publish with no replacement. If the rename
    // is uncertain, leave the fixed owned temp untouched for explicit recovery.
    file=Handle{INVALID_HANDLE_VALUE};
    if(!MoveFileExW(tmp.c_str(),final.c_str(),MOVEFILE_WRITE_THROUGH))return false;
    const auto after=read(lease);
    return after.state==ReadState::present&&after.record&&
      matches(*after.record,desired.record->manifest_digest);
  }catch(...){return false;}
}
} // namespace hagemi::installer_session::runtime_ready_store
#endif
