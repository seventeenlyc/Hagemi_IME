#pragma once
#ifdef _WIN32
#include "../installer_root/windows_protected_root.hpp"
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace hagemi::installer_payload {
// Read-only proof for one caller-selected, externally authenticated manifest
// entry. The ProtectedRoot must outlive downstream use. This is not a manifest
// authenticity check, full inventory closure, nor authorization to register.
constexpr std::uint64_t kMaxPayloadBytes = 1024ull*1024*1024;
using Digest = std::array<unsigned char,32>;
namespace detail {
inline int hex(char c) noexcept {
  if(c>='0'&&c<='9') return c-'0';
  if(c>='a'&&c<='f') return c-'a'+10;
  return -1;
}
inline bool parse(std::string_view s,Digest& out) noexcept {
  if(s.size()!=64) return false;
  for(size_t i=0;i<out.size();++i) {
    const auto hi=hex(s[i*2]),lo=hex(s[i*2+1]);
    if(hi<0||lo<0) return false;
    out[i]=static_cast<unsigned char>(hi*16+lo);
  }
  return true;
}
struct Alg {
  BCRYPT_ALG_HANDLE value=nullptr;
  ~Alg(){if(value) BCryptCloseAlgorithmProvider(value,0);}
  Alg()=default; Alg(const Alg&)=delete; Alg& operator=(const Alg&)=delete;
};
struct Hash {
  BCRYPT_HASH_HANDLE value=nullptr;
  ~Hash(){if(value) BCryptDestroyHash(value);}
  Hash()=default; Hash(const Hash&)=delete; Hash& operator=(const Hash&)=delete;
};
inline bool digest_handle(HANDLE file,std::uint64_t expected_size,Digest& output) {
  LARGE_INTEGER size{}, origin{};
  if(!GetFileSizeEx(file,&size)||size.QuadPart<0||
     static_cast<std::uint64_t>(size.QuadPart)!=expected_size||
     !SetFilePointerEx(file,origin,nullptr,FILE_BEGIN)) return false;
  Alg alg;
  if(BCryptOpenAlgorithmProvider(&alg.value,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return false;
  DWORD got=0,digest_size=0,object_size=0;
  if(BCryptGetProperty(alg.value,BCRYPT_HASH_LENGTH,reinterpret_cast<PUCHAR>(&digest_size),
                        sizeof(digest_size),&got,0)<0||got!=sizeof(digest_size)||digest_size!=output.size()||
     BCryptGetProperty(alg.value,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&object_size),
                        sizeof(object_size),&got,0)<0||got!=sizeof(object_size)||
      !object_size||object_size>1024*1024) return false;
  std::vector<unsigned char> object(object_size);
  Hash hash;
  if(BCryptCreateHash(alg.value,&hash.value,object.data(),object_size,nullptr,0,0)<0) return false;
  std::array<unsigned char,64*1024> buf{};
  auto remaining=expected_size;
  while(remaining) {
    const auto count=static_cast<DWORD>(std::min<std::uint64_t>(buf.size(),remaining));
    DWORD n=0;
    if(!ReadFile(file,buf.data(),count,&n,nullptr)||!n||n>count||
       BCryptHashData(hash.value,buf.data(),n,0)<0) return false;
    remaining-=n;
  }
  DWORD tail=0;
  if(!ReadFile(file,buf.data(),1,&tail,nullptr)||tail||
     !GetFileSizeEx(file,&size)||size.QuadPart<0||
     static_cast<std::uint64_t>(size.QuadPart)!=expected_size) return false;
  if(BCryptFinishHash(hash.value,output.data(),static_cast<ULONG>(output.size()),0)<0) return false;
  // Reset the borrowed handle for any subsequent guarded read.
  return SetFilePointerEx(file,origin,nullptr,FILE_BEGIN)!=FALSE;
}
} // namespace detail

inline bool verify_payload(hagemi::installer_root::ProtectedRoot& root,
                           const std::filesystem::path& path,
                           std::uint64_t expected_size,
                           std::string_view expected_sha256) noexcept {
  try {
    Digest expected{},actual{};
    if(!expected_size||expected_size>kMaxPayloadBytes||
       !detail::parse(expected_sha256,expected)) return false;
    const auto file=root.hold_payload(path);
    if(!file||!detail::digest_handle(*file,expected_size,actual)) return false;
    return actual==expected;
  } catch(...) { return false; }
}
} // namespace hagemi::installer_payload
#endif
