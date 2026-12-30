#pragma once
#ifdef _WIN32
#include "../../src/installer_generation/windows_generation_import.hpp"
#include "../../src/installer_generation/windows_generation_cleanup.hpp"
#include "payload_resources.hpp"
#include "../../src/installer_generation/curated_profile.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <vector>
#include <algorithm>
#include <string_view>

namespace hagemi::setup_embedded {
using namespace hagemi::installer_generation;
namespace fs=std::filesystem;
using hagemi::installer_root::detail::Handle;
using win_detail::Digest;
struct Resource {const char* bytes=nullptr;DWORD size=0;};
inline Resource resource(unsigned id)noexcept{
  if(id>65535)return {};
  const auto module=GetModuleHandleW(nullptr);
  const auto r=FindResourceW(module,MAKEINTRESOURCEW(id),RT_RCDATA);
  if(!r)return {};
  const auto h=LoadResource(module,r);
  const DWORD size=SizeofResource(module,r);
  return {h?static_cast<const char*>(LockResource(h)):nullptr,size};
}
inline bool hash_resource(Resource r,Digest& output) {
  if(!r.bytes||!r.size||r.size>kMaxGenerationBytes)return false;
  hagemi::installer_payload::detail::Alg alg;
  if(BCryptOpenAlgorithmProvider(&alg.value,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
  DWORD got=0,digest_size=0,object_size=0;
  if(BCryptGetProperty(alg.value,BCRYPT_HASH_LENGTH,reinterpret_cast<PUCHAR>(&digest_size),sizeof(digest_size),&got,0)<0||
     got!=sizeof(digest_size)||digest_size!=output.size()||
     BCryptGetProperty(alg.value,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&object_size),sizeof(object_size),&got,0)<0||
     got!=sizeof(object_size)||!object_size||object_size>1024*1024)return false;
  std::vector<unsigned char> object(object_size);
  hagemi::installer_payload::detail::Hash hash;
  return BCryptCreateHash(alg.value,&hash.value,object.data(),object_size,nullptr,0,0)>=0&&
     BCryptHashData(hash.value,reinterpret_cast<PUCHAR>(const_cast<char*>(r.bytes)),r.size,0)>=0&&
     BCryptFinishHash(hash.value,output.data(),static_cast<ULONG>(output.size()),0)>=0;
}
inline bool resource_matches(Resource r,std::uint64_t size,std::string_view sha){
  Digest expected{},actual{};
  return r.bytes&&r.size==size&&hagemi::installer_payload::detail::parse(sha,expected)&&
         hash_resource(r,actual)&&actual==expected;
}
// Explicit, independently pinned preview profiles. Never infer an accepted
// inventory count from generated entries or a caller-supplied digest.
inline constexpr std::string_view kHistoricalManifest="22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257";
inline constexpr std::string_view kFirstRunCandidateManifest="0a164bde73159f73f14b14b343135afeef69c85235a8947190c6c95931abbbad";
// Build-only explicit 91-member profile; no runtime argument can select it.
// The digest is produced by the independently pinned same-source staging step.
#if defined(HAGEMI_HOSTED_SETUP_TEST) && !defined(HAGEMI_OWNER_TRIAL_BUILD) && !defined(HAGEMI_TRIAL_HOSTED_TEST)
inline constexpr bool kHostedLauncherCandidate=generated::hosted_launcher_candidate;
#else
static_assert(!generated::hosted_launcher_candidate,"Hosted-only launcher candidate rejected");
inline constexpr bool kHostedLauncherCandidate=false;
#endif
// Owner launcher resources are separately marked and require both explicit
// owner switches plus a compiler-bound independently supplied manifest.
#if defined(HAGEMI_OWNER_LAUNCHER_TRIAL_BUILD)
#if !defined(HAGEMI_OWNER_TRIAL_BUILD) || !defined(HAGEMI_TRIAL_HOSTED_TEST) || !defined(HAGEMI_OWNER_LAUNCHER_MANIFEST)
#error Owner launcher trial requires explicit owner bootstrap and manifest
#endif
static_assert(generated::owner_launcher_candidate && !generated::hosted_launcher_candidate,
              "Owner launcher trial requires separate owner resources");
static_assert(generated::manifest_digest==HAGEMI_OWNER_LAUNCHER_MANIFEST,
              "Owner launcher resource digest differs from independently supplied manifest");
static_assert(generated::manifest_digest!=kHistoricalManifest && generated::manifest_digest!=kFirstRunCandidateManifest,
              "Historical generation forbidden in owner launcher variant");
inline constexpr bool kOwnerLauncherCandidate=true;
#else
static_assert(!generated::owner_launcher_candidate,"Owner launcher resource requires explicit owner launcher build");
inline constexpr bool kOwnerLauncherCandidate=false;
#endif
#if defined(HAGEMI_CURATED_HOSTED_SETUP) && defined(HAGEMI_CURATED_OWNER_TRIAL_BUILD)
#error Curated hosted and owner profiles must not be mixed
#endif
#if defined(HAGEMI_CURATED_OWNER_TRIAL_BUILD)
#if !defined(HAGEMI_OWNER_TRIAL_BUILD) || !defined(HAGEMI_TRIAL_HOSTED_TEST) || !defined(HAGEMI_EMBEDDED_TRANSACTION_ONLY) || defined(HAGEMI_OWNER_LAUNCHER_TRIAL_BUILD) || !defined(HAGEMI_CURATED_OWNER_MANIFEST)
#error Curated owner setup requires separate explicit owner bootstrap and digest
#endif
static_assert(generated::curated_owner_candidate && !kHostedLauncherCandidate && !kOwnerLauncherCandidate,
              "Curated owner resources required");
static_assert(generated::manifest_digest==HAGEMI_CURATED_OWNER_MANIFEST && generated::entries.size()==92,
              "Curated owner resource digest/count mismatch");
inline constexpr bool kCuratedOwnerCandidate=true;
#else
inline constexpr bool kCuratedOwnerCandidate=false;
#endif
#if defined(HAGEMI_CURATED_HOSTED_SETUP)
#if !defined(HAGEMI_HOSTED_SETUP_TEST) || defined(HAGEMI_OWNER_TRIAL_BUILD) || defined(HAGEMI_TRIAL_HOSTED_TEST) || !defined(HAGEMI_CURATED_MANIFEST)
#error Curated hosted setup must be a separate explicit hosted fixture
#endif
static_assert(generated::curated_hosted_candidate && !kHostedLauncherCandidate && !kOwnerLauncherCandidate,
              "Curated hosted resources required");
static_assert(generated::manifest_digest==HAGEMI_CURATED_MANIFEST && generated::entries.size()==92,
              "Curated resource digest/count mismatch");
inline constexpr bool kCuratedHostedCandidate=true;
#else
#if !defined(HAGEMI_CURATED_OWNER_TRIAL_BUILD)
static_assert(generated::entries.size()!=92,"Curated resources require an explicit curated build");
#endif
inline constexpr bool kCuratedHostedCandidate=false;
#endif
inline constexpr std::size_t kExpectedMemberCount=(kCuratedHostedCandidate||kCuratedOwnerCandidate)?curated_profile::count:(kHostedLauncherCandidate||kOwnerLauncherCandidate)?91:
    generated::manifest_digest==kHistoricalManifest?85:
    generated::manifest_digest==kFirstRunCandidateManifest?89:0;
#if defined(HAGEMI_OWNER_TRIAL_BUILD) && !defined(HAGEMI_OWNER_LAUNCHER_TRIAL_BUILD) && !defined(HAGEMI_CURATED_OWNER_TRIAL_BUILD)
static_assert(generated::manifest_digest==kHistoricalManifest,
              "First-run candidate is hosted test only; owner build requires real startup acceptance");
#endif
inline std::optional<Manifest> validate_embedded(){
  const auto m=resource(generated::manifest_id);
  Digest expected{};
  if(!m.bytes||!m.size||m.size>kMaxManifestBytes||
     !hagemi::installer_payload::detail::parse(generated::manifest_digest,expected))return std::nullopt;
  auto manifest=win_detail::authenticated_manifest(std::string_view(m.bytes,m.size),expected);
  if(!kExpectedMemberCount||!manifest||manifest->files.size()!=kExpectedMemberCount||manifest->files.size()!=generated::entries.size())return std::nullopt;
  if((kCuratedHostedCandidate||kCuratedOwnerCandidate)&&!curated_profile::exact_dictionary(manifest->files))return std::nullopt;
  if(kHostedLauncherCandidate||kOwnerLauncherCandidate||kCuratedHostedCandidate||kCuratedOwnerCandidate){
    for(std::string_view name:{"x64/HagemiIME-FirstRun.exe",
        "x64/first_run/enable_installed_tip.ps1","x64/first_run/initialize_rime_defaults.ps1",
        "x64/first_run/ensure_user_tip.ps1","x64/first_run/enable_user_tip_targeted.ps1",
        "x64/first_run/user_tip_targeted_windows.ps1","x64/HagemiIMEx64.dll","x86/HagemiIME.dll"}){
      if(std::none_of(manifest->files.begin(),manifest->files.end(),
          [name](const auto& f){return f.path==name;}))return std::nullopt;
    }
  }
  for(size_t k=0;k<manifest->files.size();++k){
    const auto& file=manifest->files[k];
    const auto& row=generated::entries[k];
    if(row.id!=1000+k||row.path!=file.path||row.size!=file.bytes||row.sha!=file.sha256||
       !resource_matches(resource(row.id),row.size,row.sha))return std::nullopt;
  }
  return manifest;
}
// This source is only created under the authenticated OS Program Files
// parent, at a fresh cryptographically random product-specific name. It is
// never supplied by a command-line path or unpacked to a user-writable TEMP.
inline bool write_resource(const fs::path& path,Resource r){
  if(!r.bytes||!r.size)return false;
  import_detail::Descriptor security;
  if(!security.initialize(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)"))return false;
  Handle out(CreateFileW(path.c_str(),GENERIC_WRITE|FILE_READ_ATTRIBUTES,0,&security.attributes,CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
  if(!out.valid()||!hagemi::installer_root::detail::canonical_handle(out.value,path,false))return false;
  DWORD offset=0;
  while(offset<r.size){
    const DWORD count=(r.size-offset)>65536u?65536u:r.size-offset;
    DWORD wrote=0;
    if(!WriteFile(out.value,r.bytes+offset,count,&wrote,nullptr)||wrote!=count)return false;
    offset+=wrote;
  }
  return FlushFileBuffers(out.value)!=FALSE;
}
inline bool extract_owned(const fs::path& fresh_source,const Manifest& manifest){
  try{
    if(!import_detail::create_protected_directory(fresh_source))return false;
    for(const auto& [_,m]:manifest.members)
      if(m.directory&&!import_detail::create_protected_directory(fresh_source/win_detail::native_path(m.path)))return false;
    for(size_t k=0;k<manifest.files.size();++k)
      if(!write_resource(fresh_source/win_detail::native_path(manifest.files[k].path),
                         resource(generated::entries[k].id)))return false;
    return write_resource(fresh_source/win_detail::native_path(kManifestName),resource(generated::manifest_id));
  }catch(...){return false;}
}
// Success cleanup only. Re-authenticate the exact inventory before deleting
// the explicitly named owned files; never use recursive wildcard removal.
inline bool cleanup_owned(const fs::path& source,const Manifest& manifest){
  using namespace cleanup_detail;
  try{
    auto proof=VerifiedGeneration::open(source,generated::manifest_digest);
    if(!proof)return false;
    // Reauthenticate every file through the same DELETE-capable handle that
    // will dispose of it. Never use a path-only DeleteFile/RemoveDirectory.
    proof.reset();
    auto target=open_for_delete(source,true,true);
    if(!target)return false;
    std::vector<Item> dirs,files;
    for(const auto& member:manifest.members){
      if(!member.second.directory)continue;
      const auto path=source/win_detail::native_path(member.second.path);
      auto h=open_for_delete(path,true);if(!h)return false;
      const auto depth=1u+static_cast<unsigned>(std::count(member.second.path.begin(),member.second.path.end(),'/'));
      dirs.push_back({path,std::move(*h),depth});
    }
    for(const auto& entry:manifest.files){
      const auto path=source/win_detail::native_path(entry.path);
      auto h=open_for_delete(path,false);
      if(!h||!matches_digest(h->value,entry.bytes,entry.sha256))return false;
      files.push_back({path,std::move(*h),0});
    }
    const auto mf=source/win_detail::native_path(kManifestName);
    auto h=open_for_delete(mf,false);LARGE_INTEGER size{};
    if(!h||!GetFileSizeEx(h->value,&size)||size.QuadPart<=0||
       static_cast<std::uint64_t>(size.QuadPart)>kMaxManifestBytes||
       !matches_digest(h->value,static_cast<std::uint64_t>(size.QuadPart),generated::manifest_digest)||
       !exact_names(source,manifest))return false;
    files.push_back({mf,std::move(*h),0});
    std::sort(dirs.begin(),dirs.end(),[](const Item& a,const Item& b){return a.depth>b.depth;});
    for(auto& item:files)if(!dispose(item))return false;
    for(auto& item:dirs)if(!dispose(item))return false;
    Item root{source,std::move(*target),0};
    return dispose(root);
  }catch(...){return false;}
}
} // namespace hagemi::setup_embedded
#endif
