#pragma once
#ifdef _WIN32
#include "generation_manifest.hpp"
#include "../installer_payload/windows_payload_digest.hpp"
#include <set>

namespace hagemi::installer_generation {
namespace win_detail {
namespace fs=std::filesystem;
using hagemi::installer_root::ProtectedRoot;
using hagemi::installer_payload::Digest;
inline fs::path native_path(std::string_view p){
  std::wstring out;
  for(char c:p)out.push_back(c=='/'?L'\\':static_cast<wchar_t>(c));
  return fs::path(out);
}
struct FindHandle{
  HANDLE handle;
  explicit FindHandle(HANDLE h):handle(h){}
  ~FindHandle(){if(handle!=INVALID_HANDLE_VALUE)FindClose(handle);}
  FindHandle(const FindHandle&)=delete;
};
inline bool unnamed_stream_only(const fs::path& path,bool directory){
  WIN32_FIND_STREAM_DATA data{};
  FindHandle h(FindFirstStreamW(path.c_str(),FindStreamInfoStandard,&data,0));
  if(h.handle==INVALID_HANDLE_VALUE)return directory&&GetLastError()==ERROR_HANDLE_EOF;
  bool seen=false;
  do {
    if(seen||std::wstring_view(data.cStreamName)!=L"::$DATA")return false;
    seen=true;
  }while(FindNextStreamW(h.handle,&data));
  return GetLastError()==ERROR_HANDLE_EOF&&seen;
}
inline bool hash_manifest_bytes(std::string_view bytes,Digest& output){
  hagemi::installer_payload::detail::Alg alg;
  if(bytes.empty()||bytes.size()>kMaxManifestBytes||
     BCryptOpenAlgorithmProvider(&alg.value,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
  DWORD got=0,digest_size=0,object_size=0;
  if(BCryptGetProperty(alg.value,BCRYPT_HASH_LENGTH,reinterpret_cast<PUCHAR>(&digest_size),sizeof(digest_size),&got,0)<0||
     got!=sizeof(digest_size)||digest_size!=output.size()||
     BCryptGetProperty(alg.value,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&object_size),sizeof(object_size),&got,0)<0||
     got!=sizeof(object_size)||!object_size||object_size>1024*1024)return false;
  std::vector<unsigned char> object(object_size);
  hagemi::installer_payload::detail::Hash hash;
  if(BCryptCreateHash(alg.value,&hash.value,object.data(),object_size,nullptr,0,0)<0)return false;
  auto* input=reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data()));
  return BCryptHashData(hash.value,input,static_cast<ULONG>(bytes.size()),0)>=0&&
         BCryptFinishHash(hash.value,output.data(),static_cast<ULONG>(output.size()),0)>=0;
}
inline std::optional<Manifest> authenticated_manifest(std::string_view bytes,const Digest& expected){
  Digest actual{};
  if(!hash_manifest_bytes(bytes,actual)||actual!=expected)return std::nullopt;
  return parse_manifest(bytes);
}
inline bool enumerate(const fs::path& root,const Manifest& manifest){
  // All expected files and their ancestors are held and ACL-checked
  // before enumeration. The caller must hold the product operation lease.
  // Privileged out-of-band changes remain outside this contract.
  std::set<std::string> seen;
  if(!unnamed_stream_only(root,true))return false;
  std::vector<std::string> dirs{""};
  for(const auto& [_,member]:manifest.members)if(member.directory)dirs.push_back(member.path);
  for(const auto& dir:dirs){
    const auto absolute=dir.empty()?root:root/native_path(dir);
    WIN32_FIND_DATAW data{};
    FindHandle h(FindFirstFileW((absolute/L"*").c_str(),&data));
    if(h.handle==INVALID_HANDLE_VALUE)return false;
    do{
      std::wstring_view wide(data.cFileName);
      if(wide==L"."||wide==L"..")continue;
      std::string name;
      for(wchar_t ch:wide){if(ch>127)return false;name.push_back(static_cast<char>(ch));}
      const auto relative=dir.empty()?name:dir+"/"+name;
      const auto key=fold(relative);
      const auto found=manifest.members.find(key);
      const bool directory=(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
      if(data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT||
         found==manifest.members.end()||found->second.path!=relative||
         found->second.directory!=directory||!seen.insert(key).second||
         !unnamed_stream_only(root/native_path(relative),directory))return false;
    }while(FindNextFileW(h.handle,&data));
    if(GetLastError()!=ERROR_NO_MORE_FILES)return false;
  }
  return seen.size()==manifest.members.size();
}
} // namespace win_detail

// Read-only whole-generation proof. Expected manifest SHA must come from an
// authenticated release or durable product record bound to one. Never accept
// a digest supplied by the generation itself. Hold the operation lease for
// the entire check. A privileged move requires release, move under the lease,
// then reopen/reverify before registration; this object is not a move permit.
class VerifiedGeneration {
 public:
  VerifiedGeneration(VerifiedGeneration&&)=default;
  VerifiedGeneration& operator=(VerifiedGeneration&&)=default;
  VerifiedGeneration(const VerifiedGeneration&)=delete;
  VerifiedGeneration& operator=(const VerifiedGeneration&)=delete;
  const Manifest& manifest()const noexcept{return manifest_;}
  const std::filesystem::path* held_root_path()const noexcept{return guard_.held_root_path();}
  const std::string* held_manifest_digest()const noexcept{return held_root_path()?&digest_:nullptr;}
  static std::optional<VerifiedGeneration> open(const std::filesystem::path& root,
                                                std::string_view expected_digest) noexcept {
    try{
      using namespace win_detail;
      Digest expected{};
      if(!hagemi::installer_payload::detail::parse(expected_digest,expected))return std::nullopt;
      auto guard=ProtectedRoot::open(root);
      if(!guard)return std::nullopt;
      const auto mf=guard->hold_payload(native_path(kManifestName));
      LARGE_INTEGER size{};
      if(!mf||!GetFileSizeEx(*mf,&size)||size.QuadPart<=0||static_cast<std::uint64_t>(size.QuadPart)>kMaxManifestBytes)return std::nullopt;
      const auto len=static_cast<std::uint64_t>(size.QuadPart);
      LARGE_INTEGER zero{};
      if(!SetFilePointerEx(*mf,zero,nullptr,FILE_BEGIN))return std::nullopt;
      std::string bytes(static_cast<size_t>(len),'\0');
      size_t offset=0;
      while(offset<bytes.size()){
        DWORD got=0;const auto want=static_cast<DWORD>(bytes.size()-offset);
        if(!ReadFile(*mf,bytes.data()+offset,want,&got,nullptr)||!got||got>want)return std::nullopt;
        offset+=got;
      }
      DWORD tail=0;char extra=0;
      if(!ReadFile(*mf,&extra,1,&tail,nullptr)||tail||!GetFileSizeEx(*mf,&size)||
         size.QuadPart<0||static_cast<std::uint64_t>(size.QuadPart)!=len)return std::nullopt;
      // One immutable local byte buffer is both authenticated and parsed.
      // No second file read can supply a different parser input.
      auto manifest=authenticated_manifest(bytes,expected);if(!manifest)return std::nullopt;
      for(const auto& entry:manifest->files)
        if(!hagemi::installer_payload::verify_payload(*guard,native_path(entry.path),entry.bytes,entry.sha256))return std::nullopt;
      if(!enumerate(root,*manifest))return std::nullopt;
      return std::optional<VerifiedGeneration>(VerifiedGeneration(std::move(*guard),std::move(*manifest),std::string(expected_digest)));
    }catch(...){return std::nullopt;}
  }
 private:
  VerifiedGeneration(hagemi::installer_root::ProtectedRoot guard, Manifest manifest,std::string digest)
      :guard_(std::move(guard)),manifest_(std::move(manifest)),digest_(std::move(digest)){}
  hagemi::installer_root::ProtectedRoot guard_;
  Manifest manifest_;
  std::string digest_;
};
} // namespace hagemi::installer_generation
#endif
