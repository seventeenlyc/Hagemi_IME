#pragma once
#ifdef _WIN32
#include "../../src/installer_generation/windows_generation_import.hpp"
#include "payload_resources.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <vector>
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
inline std::optional<Manifest> validate_embedded(){
  const auto m=resource(generated::manifest_id);
  Digest expected{};
  if(!m.bytes||!m.size||m.size>kMaxManifestBytes||
     !hagemi::installer_payload::detail::parse(generated::manifest_digest,expected))return std::nullopt;
  auto manifest=win_detail::authenticated_manifest(std::string_view(m.bytes,m.size),expected);
  if(!manifest||manifest->files.size()!=85||manifest->files.size()!=generated::entries.size())return std::nullopt;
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
  auto proof=VerifiedGeneration::open(source,generated::manifest_digest);
  if(!proof)return false;
  proof.reset();
  for(const auto& f:manifest.files)
    if(!DeleteFileW((source/win_detail::native_path(f.path)).c_str()))return false;
  if(!DeleteFileW((source/win_detail::native_path(kManifestName)).c_str()))return false;
  for(auto i=manifest.members.rbegin();i!=manifest.members.rend();++i)
    if(i->second.directory&&!RemoveDirectoryW((source/win_detail::native_path(i->second.path)).c_str()))return false;
  return RemoveDirectoryW(source.c_str())!=FALSE;
}
} // namespace hagemi::setup_embedded
#endif
