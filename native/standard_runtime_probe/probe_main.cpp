// Standalone hosted-only read-only probe. No registry/data writes or process creation.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <array>
#include <filesystem>
#include <iostream>
#include <string_view>
#include "../HagemiRegistrationObserver.hpp"
#include "installer_session/windows_runtime_ready_guard.hpp"
#ifndef HAGEMI_STANDARD_RUNTIME_PROBE
#error Fixture only
#endif
namespace fs=std::filesystem;
namespace session=hagemi::installer_session;
namespace reg=hagemi::installer_registration_native;
using hagemi::installer_root::detail::Handle;
constexpr std::string_view kCandidate="0a164bde73159f73f14b14b343135afeef69c85235a8947190c6c95931abbbad";
bool denied(const fs::path& path,DWORD rights){
  Handle h(CreateFileW(path.c_str(),rights,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
    nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  const auto code=GetLastError();
  return !h.valid()&&code==ERROR_ACCESS_DENIED;
}
int wmain(int argc,wchar_t** argv){
  if(argc!=2)return 2;
  const std::wstring_view verb(argv[1]);
  if(verb!=L"--present"&&verb!=L"--absent")return 2;
  if(!session::runtime_guard_detail::ordinary_medium()||
     !session::program_files_detail::native_amd64())return 3;
  auto parent=session::ProgramFilesParent::open();if(!parent)return 4;
  const auto root=parent->path()/L"HagemiIME";
  const auto marker=root/L"runtime-ready.v1";
  auto proof=session::WindowsRuntimeReadyGuard::open();
  if(verb==L"--absent"){
    const auto attrs=GetFileAttributesW(marker.c_str());
    const auto code=GetLastError();
    return !proof&&attrs==INVALID_FILE_ATTRIBUTES&&(code==ERROR_FILE_NOT_FOUND||code==ERROR_PATH_NOT_FOUND)?0:50;
  }
  if(!proof)return 51;
  const auto* active=proof->generation().held_root_path();
  const auto* digest=proof->generation().held_manifest_digest();
  if(!active||!digest||*digest!=kCandidate||proof->generation().manifest().files.size()!=89)return 52;
  const HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
  if(FAILED(hr))return 53;
  struct Uninit{~Uninit(){CoUninitialize();}} uninit;
  reg::WindowsRegistrationObserver observer(*active);
  const auto state=observer.inspect_first_run();
  if(state==reg::WindowsRegistrationObserver::FirstRunRegistration::unknown)return 54;
  // Release all readiness/generation holds before checking ACL denial so
  // sharing violations cannot masquerade as read-only access enforcement.
  proof.reset();
  for(DWORD rights:std::array<DWORD,4>{GENERIC_WRITE,DELETE,WRITE_DAC,WRITE_OWNER}){
    if(!denied(marker,rights))return 55;
  }
  if(!denied(root/L"journal.v1",GENERIC_READ)||!denied(root/L"hagemi-install.lock",GENERIC_READ))return 56;
  return 0;
}
