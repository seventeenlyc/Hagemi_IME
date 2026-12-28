#pragma once
#ifdef _WIN32
#include "windows_generation_slots.hpp"
#include <algorithm>
#include <cstddef>
#include <utility>

namespace hagemi::installer_generation {
namespace cleanup_detail {
using namespace slot_detail;
using hagemi::installer_root::detail::Handle;
struct Item {
  fs::path path;
  Handle handle;
  unsigned depth;
};
inline bool only_default_stream(HANDLE h,bool directory) noexcept {
  alignas(FILE_STREAM_INFO) std::array<unsigned char,4096> buffer{};
  if(!GetFileInformationByHandleEx(h,FileStreamInfo,buffer.data(),static_cast<DWORD>(buffer.size())))
    return directory&&GetLastError()==ERROR_HANDLE_EOF;
  const auto* stream=reinterpret_cast<const FILE_STREAM_INFO*>(buffer.data());
  constexpr std::wstring_view default_stream=L"::$DATA";
  return stream->NextEntryOffset==0&&stream->StreamNameLength==default_stream.size()*sizeof(wchar_t)&&
         offsetof(FILE_STREAM_INFO,StreamName)+stream->StreamNameLength<=buffer.size()&&
         std::wstring_view(stream->StreamName,stream->StreamNameLength/sizeof(wchar_t))==default_stream;
}
inline std::optional<Handle> open_for_delete(const fs::path& p,bool directory,bool root=false){
  const DWORD access=DELETE|READ_CONTROL|(directory?FILE_READ_ATTRIBUTES:GENERIC_READ);
  Handle h(CreateFileW(p.c_str(),access,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
      FILE_FLAG_OPEN_REPARSE_POINT|(directory?FILE_FLAG_BACKUP_SEMANTICS:FILE_ATTRIBUTE_NORMAL),nullptr));
  BY_HANDLE_FILE_INFORMATION info{};
  if(!h.valid()||!hagemi::installer_root::detail::canonical_handle(h.value,p,directory)||
     !GetFileInformationByHandle(h.value,&info)||(info.dwFileAttributes&FILE_ATTRIBUTE_READONLY)||
     !hagemi::installer_root::detail::protected_security(h.value,root)||!only_default_stream(h.value,directory))
    return std::nullopt;
  return std::optional<Handle>(std::move(h));
}
inline bool matches_digest(HANDLE h,std::uint64_t size,std::string_view digest){
  hagemi::installer_payload::Digest wanted{},actual{};
  return size>0&&size<=kMaxGenerationBytes&&hagemi::installer_payload::detail::parse(digest,wanted)&&
         hagemi::installer_payload::detail::digest_handle(h,size,actual)&&actual==wanted;
}
// All paths were already authenticated by a complete VerifiedGeneration.
// This second enumeration uses held DELETE handles, so only names and types
// are compared here. Stream and link checks are repeated by open_for_delete
// through authenticated handles. The protected ACL and
// exclusive product lease exclude untrusted/legitimate concurrent mutations.
inline bool exact_names(const fs::path& root,const Manifest& manifest){
  std::set<std::string> seen;
  std::vector<std::string> dirs{""};
  for(const auto& entry:manifest.members)if(entry.second.directory)dirs.push_back(entry.second.path);
  for(const auto& dir:dirs){
    const auto absolute=dir.empty()?root:root/win_detail::native_path(dir);
    WIN32_FIND_DATAW data{};
    win_detail::FindHandle search(FindFirstFileW((absolute/L"*").c_str(),&data));
    if(search.handle==INVALID_HANDLE_VALUE)return false;
    do{
      const std::wstring_view name(data.cFileName);
      if(name==L"."||name==L"..")continue;
      std::string ascii;
      for(auto c:name){if(c>127)return false;ascii.push_back(static_cast<char>(c));}
      const auto relative=dir.empty()?ascii:dir+"/"+ascii;
      const auto key=fold(relative);
      const auto wanted=manifest.members.find(key);
      if(wanted==manifest.members.end()||wanted->second.path!=relative||
         wanted->second.directory!=bool(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
         (data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||!seen.insert(key).second)return false;
    }while(FindNextFileW(search.handle,&data));
    if(GetLastError()!=ERROR_NO_MORE_FILES)return false;
  }
  return seen.size()==manifest.members.size();
}
inline bool dispose(Item& member){
  FILE_DISPOSITION_INFO request{TRUE};
  if(!SetFileInformationByHandle(member.handle.value,FileDispositionInfo,&request,sizeof(request)))return false;
  // The kernel deletes this exact previously authenticated member on close.
  member.handle=Handle(INVALID_HANDLE_VALUE);
  const auto attrs=GetFileAttributesW(member.path.c_str());
  return attrs==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
}
}
enum class CleanupOutcome { refused, cleaned, ambiguous };

// Explicit cleanup of exactly one obsolete, fully authenticated generation
// in a valid terminal journal. No recursive path deletion, no replacement,
// no user-data access, no journal deletion/turnover. A partial deletion is
// manual recovery, never permission to retry against a damaged inventory.
namespace cleanup_detail {
// Internal implementation: production always uses dispose; hosted tests can
// fail a subsequent disposition after a real first disposition succeeded.
template<class RegistrationObserver,class Disposition>
CleanupOutcome cleanup_terminal_generation_impl(const hagemi::installer_root::InstallLease& lease,
    const hagemi::install_journal::Record& r,std::string_view trusted_previous,
    std::string_view trusted_incoming,RegistrationObserver&& observe_registration,
    Disposition&& disposition) noexcept {
  bool attempted=false;
  try{
    const auto* root=lease.held_root_path();
    if(!root||root->filename()!=L"HagemiIME"||!valid(r)||
       r.previous_digest!=trusted_previous||r.incoming_digest!=trusted_incoming||
       (r.phase!=Phase::committed&&r.phase!=Phase::reverted))return CleanupOutcome::refused;
    WindowsRecordStore store(*root,StoreSecurity::protected_product);
    if(!exact_journal(store,r))return CleanupOutcome::refused;
    const auto registration=observe_registration();
    if(!registration)return CleanupOutcome::refused;
    auto held=inspect_all(*root,r);
    if(recover(r,held.snapshot(*registration))!=Recovery::cleanup_ready)return CleanupOutcome::refused;
    // The canonical model has no terminal state requiring both slots to be
    // deleted. Refuse any other shape, never infer a cleanup from disk names.
    const bool parked=held.parked.image==Image::previous&&held.staged.image==Image::absent;
    const bool staged=held.staged.image==Image::incoming&&held.parked.image==Image::absent;
    if(parked==staged)return CleanupOutcome::refused;
    auto& obsolete=parked?held.parked:held.staged;
    if(!obsolete.proof)return CleanupOutcome::refused;
    const auto path=*root/(parked?L"parked":L"staged");
    const auto digest=parked?trusted_previous:trusted_incoming;
    const Manifest manifest=obsolete.proof->manifest();
    if(observe_registration()!=registration||!exact_journal(store,r))return CleanupOutcome::refused;
    // Keep the product lease and all other slot proofs, release ONLY the
    // obsolete image's read handles, then preflight every delete handle and
    // hash every file again through the same delete-capable handle.
    obsolete.proof.reset();
    auto target=open_for_delete(path,true,true);
    if(!target)return CleanupOutcome::refused;
    std::vector<Item> dirs,files;
    for(const auto& member:manifest.members){
      if(!member.second.directory)continue;
      const auto dir=path/win_detail::native_path(member.second.path);
      auto h=open_for_delete(dir,true);if(!h)return CleanupOutcome::refused;
      const auto depth=1u+static_cast<unsigned>(std::count(member.second.path.begin(),member.second.path.end(),'/'));
      dirs.push_back({dir,std::move(*h),depth});
    }
    for(const auto& entry:manifest.files){
      const auto file=path/win_detail::native_path(entry.path);
      auto h=open_for_delete(file,false);
      if(!h||!matches_digest(h->value,entry.bytes,entry.sha256))return CleanupOutcome::refused;
      files.push_back({file,std::move(*h),0});
    }
    const auto manifest_path=path/win_detail::native_path(kManifestName);
    auto manifest_handle=open_for_delete(manifest_path,false);LARGE_INTEGER size{};
    if(!manifest_handle||!GetFileSizeEx(manifest_handle->value,&size)||size.QuadPart<=0||
       static_cast<std::uint64_t>(size.QuadPart)>kMaxManifestBytes||
       !matches_digest(manifest_handle->value,static_cast<std::uint64_t>(size.QuadPart),digest)||
       !exact_names(path,manifest)||observe_registration()!=registration||!exact_journal(store,r))
      return CleanupOutcome::refused;
    files.push_back({manifest_path,std::move(*manifest_handle),0});
    std::sort(dirs.begin(),dirs.end(),[](const Item& a,const Item& b){return a.depth>b.depth;});
    attempted=true;
    for(auto& item:files)if(!disposition(item))return CleanupOutcome::ambiguous;
    for(auto& item:dirs)if(!disposition(item))return CleanupOutcome::ambiguous;
    Item obsolete_root{path,std::move(*target),0};
    if(!disposition(obsolete_root))return CleanupOutcome::ambiguous;
    auto after=inspect_all(*root,r);
    const auto after_registration=observe_registration();
    return after_registration&&*after_registration==*registration&&exact_journal(store,r)&&
           recover(r,after.snapshot(*after_registration))==Recovery::done
      ?CleanupOutcome::cleaned:CleanupOutcome::ambiguous;
  }catch(...){return attempted?CleanupOutcome::ambiguous:CleanupOutcome::refused;}
}
} // namespace cleanup_detail

template<class RegistrationObserver>
CleanupOutcome cleanup_terminal_generation(const hagemi::installer_root::InstallLease& lease,
    const hagemi::install_journal::Record& r,std::string_view trusted_previous,
    std::string_view trusted_incoming,RegistrationObserver&& observe_registration) noexcept {
  return cleanup_detail::cleanup_terminal_generation_impl(lease,r,trusted_previous,trusted_incoming,
      std::forward<RegistrationObserver>(observe_registration),cleanup_detail::dispose);
}
} // namespace hagemi::installer_generation
#endif
