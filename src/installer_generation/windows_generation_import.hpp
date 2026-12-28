#pragma once
#ifdef _WIN32
#include "windows_generation_slots.hpp"
#include <sddl.h>
#include <array>

namespace hagemi::installer_generation {
namespace import_detail {
#ifdef HAGEMI_INCOMING_IMPORT_FIXTURE
inline bool fixture_fail_after_first_copy=false;
inline unsigned fixture_copy_failure_hits=0;
#endif
namespace fs=std::filesystem;
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::detail::SecurityMemory;
struct Descriptor {
  SecurityMemory memory;
  SECURITY_ATTRIBUTES attributes{};
  bool initialize(const wchar_t* text) {
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(text,SDDL_REVISION_1,&memory.value,nullptr))return false;
    attributes={static_cast<DWORD>(sizeof(attributes)),memory.value,FALSE};return true;
  }
};
inline bool create_protected_directory(const fs::path& path){
  Descriptor security;
  return security.initialize(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)")&&
         CreateDirectoryW(path.c_str(),&security.attributes)!=FALSE;
}
// Only authenticated direct x86/x64 PE payload names receive ordinary-user
// execute rights. Data and manifests remain read-only; SYSTEM/admin retain
// exclusive modification, ownership and deletion permissions.
inline bool runtime_member(const fs::path& relative){
  const auto arch=relative.parent_path().wstring();
  const auto ext=relative.extension().wstring();
  using hagemi::installer_root::detail::equal_name;
  return (equal_name(arch,L"x64")||equal_name(arch,L"x86"))&&
         (equal_name(ext,L".exe")||equal_name(ext,L".dll"));
}
inline bool copy_verified_member(const fs::path& source,const fs::path& dest,std::uint64_t expected,bool runtime=false){
  using hagemi::installer_root::detail::canonical_handle;
  Handle in(CreateFileW(source.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                      FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  LARGE_INTEGER size{};
  if(!in.valid()||!canonical_handle(in.value,source,false)||!GetFileSizeEx(in.value,&size)||
     size.QuadPart<=0||static_cast<std::uint64_t>(size.QuadPart)!=expected)return false;
  Descriptor security;
  if(!security.initialize(runtime?L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)":
                                    L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)"))return false;
  Handle out(CreateFileW(dest.c_str(),GENERIC_WRITE|FILE_READ_ATTRIBUTES,0,&security.attributes,CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
  if(!out.valid()||!canonical_handle(out.value,dest,false))return false;
  std::array<char,65536> buffer{};
  std::uint64_t left=expected;
  while(left){
    DWORD got=0,written=0;
    const auto want=static_cast<DWORD>(left<buffer.size()?left:buffer.size());
    if(!ReadFile(in.value,buffer.data(),want,&got,nullptr)||!got||got>want||
       !WriteFile(out.value,buffer.data(),got,&written,nullptr)||written!=got)return false;
    left-=got;
  }
  char extra=0;DWORD tail=0;
  return ReadFile(in.value,&extra,1,&tail,nullptr)&&tail==0&&FlushFileBuffers(out.value);
}
inline std::optional<std::uint64_t> manifest_size(const fs::path& source){
  Handle in(CreateFileW(source.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                      FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  LARGE_INTEGER size{};
  if(!in.valid()||!hagemi::installer_root::detail::canonical_handle(in.value,source,false)||
     !GetFileSizeEx(in.value,&size)||size.QuadPart<=0||
     static_cast<std::uint64_t>(size.QuadPart)>kMaxManifestBytes)return std::nullopt;
  return static_cast<std::uint64_t>(size.QuadPart);
}
inline bool absent_path(const fs::path& path){
  const auto attrs=GetFileAttributesW(path.c_str());
  return attrs==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
}
inline bool inside_or_equal(const fs::path& candidate,const fs::path& root){
  auto it=candidate.begin();
  for(const auto& component:root){
    if(it==candidate.end()||!hagemi::installer_root::detail::equal_name(it->wstring(),component.wstring()))return false;
    ++it;
  }
  return true;
}
} // namespace import_detail

// Copy only an independently verified, presently held whole inventory into the
// fixed private staging slot. The caller must hold the actual product lease,
// confirm the appropriate exact journal/registry initial state, and supply
// the expected digest from an authenticated source, never from a manifest
// supplied by an untrusted caller. No arbitrary destination is exposed.
// Any failure after scratch creation retains the scratch for explicit
// recovery; do not automatically delete, overwrite or retry ambiguous effects.
inline bool import_incoming_generation(const hagemi::installer_root::InstallLease& lease,
    const VerifiedGeneration& source,std::string_view trusted_digest)noexcept{
  try{
    using namespace import_detail;
    const auto* root=lease.held_root_path();
    const auto* from=source.held_root_path();
    const auto* digest=source.held_manifest_digest();
    if(!root||root->filename()!=L"HagemiIME"||!from||!digest||!hex_sha(trusted_digest)||
       *digest!=trusted_digest||inside_or_equal(*from,*root)||inside_or_equal(*root,*from))return false;
    const auto scratch=*root/L".incoming-copy";
    const auto target=*root/L"staged";
    if(!absent_path(scratch)||!absent_path(target)||!create_protected_directory(scratch))return false;
    for(const auto& [_,member]:source.manifest().members)
      if(member.directory&&!create_protected_directory(scratch/win_detail::native_path(member.path)))return false;
    for(const auto& entry:source.manifest().files){
      const auto relative=win_detail::native_path(entry.path);
      if(!copy_verified_member(*from/relative,scratch/relative,entry.bytes,runtime_member(relative)))return false;
#ifdef HAGEMI_INCOMING_IMPORT_FIXTURE
      if(fixture_fail_after_first_copy){++fixture_copy_failure_hits;return false;}
#endif
    }
    const auto manifest=win_detail::native_path(kManifestName);
    const auto size=manifest_size(*from/manifest);
    if(!size||!copy_verified_member(*from/manifest,scratch/manifest,*size))return false;
    {
      // Authenticate the complete destination inventory before publishing.
      auto verified=VerifiedGeneration::open(scratch,trusted_digest);
      if(!verified||!absent_path(target))return false;
    }
    // The private root and operation lease remain held. The scratch proof
    // must be released for rename; re-open the published generation below.
    if(!MoveFileExW(scratch.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH))return false;
    return absent_path(scratch)&&VerifiedGeneration::open(target,trusted_digest).has_value();
  }catch(...){return false;}
}
} // namespace hagemi::installer_generation
#endif
