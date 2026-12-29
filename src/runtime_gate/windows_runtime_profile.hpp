#pragma once
#ifdef _WIN32
#include "windows_runtime_gate.hpp"
#include <filesystem>
#include <optional>
#include <system_error>
namespace hagemi::runtime_gate {
namespace fs=std::filesystem;
// Resolve the OS known folder, never the environment or a registry override.
// This function has no side effects and is also suitable for the tray menu.
inline std::optional<fs::path> current_profile() noexcept {
  PWSTR raw=nullptr;
  if(FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&raw))||!raw){
    if(raw)CoTaskMemFree(raw);return std::nullopt;
  }
  try{
    fs::path root(raw);CoTaskMemFree(raw);raw=nullptr;
    if(!detail::safe_absolute(root))return std::nullopt;
    return root/L"HagemiIME"/L"Rime";
  }catch(...){if(raw)CoTaskMemFree(raw);return std::nullopt;}
}
inline bool hosted_smoke_requested() noexcept {
  wchar_t v[4]{};
  return GetEnvironmentVariableW(L"HAGEMI_SYNTHETIC_E2E",v,4)==1&&v[0]==L'1';
}
inline std::optional<fs::path> legacy_profile() noexcept {
  if(!hosted_smoke_requested())return current_profile();
  try{const auto root=Gate::hosted_smoke_root();
    if(root)return *root/L"HagemiIME"/L"Rime";
  }catch(...){}
  return std::nullopt; // never fall back to the real profile on a broken fixture
}
inline std::unique_ptr<Gate> open_legacy_gate() noexcept {
  return hosted_smoke_requested()?Gate::open_hosted_smoke():Gate::open_current_user();
}
namespace profile_detail {
inline detail::Handle open_dir(const fs::path& path) {
  return detail::Handle(CreateFileW(path.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
    FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
    FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
}
inline bool scan(const fs::path& path,unsigned depth,std::size_t& total) {
  if(depth>64)return false;
  auto directory=open_dir(path);
  if(!directory.valid()||!detail::canonical_handle(directory.value,path,true))return false;
  std::error_code ec;fs::directory_iterator it(path,ec),end;
  if(ec)return false;
  while(it!=end){
    if(++total>200000)return false;
    const auto child=it->path();
    const DWORD attributes=GetFileAttributesW(child.c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES||(attributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    if(attributes&FILE_ATTRIBUTE_DIRECTORY){
      if(!scan(child,depth+1,total))return false;
    }else{
      detail::Handle file(CreateFileW(child.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
      if(!file.valid()||!detail::canonical_handle(file.value,child,false))return false;
    }
    it.increment(ec);if(ec)return false;
  }
  return true;
}
}
// Gate owns the ancestors and lock file; this additionally pins the profile
// root against replacement for as long as Rime holds a resource lease.
// A same-user process is not a separate security principal; no claim of
// resistance to an unrelated program rewriting arbitrary profile contents.
struct ProfileIdentity {
  fs::path path;
  DWORD volume=0,index_high=0,index_low=0;
  bool matches(const ProfileIdentity& other) const noexcept {
    try{return volume==other.volume&&index_high==other.index_high&&index_low==other.index_low&&
      installer_root::detail::equal_name(path.wstring(),other.path.wstring());}
    catch(...){return false;}
  }
};
struct HeldProfile {
  fs::path path;
  detail::Handle directory;
  ProfileIdentity identity;
};
inline std::optional<HeldProfile> open_owned_profile(const Gate& gate,const fs::path& path,
                                                      bool create) noexcept {
  try {
    if(!gate.owns_resource_for(path))return std::nullopt;
    if(create&&!CreateDirectoryW(path.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)
      return std::nullopt;
    auto directory=profile_detail::open_dir(path);
    if(!directory.valid()||!detail::canonical_handle(directory.value,path,true))return std::nullopt;
    std::size_t total=0;
    if(!profile_detail::scan(path,0,total))return std::nullopt;
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(directory.value,&info))return std::nullopt;
    return HeldProfile{path,std::move(directory),{path,info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow}};
  } catch(...) {return std::nullopt;}
}
} // namespace hagemi::runtime_gate
#endif
