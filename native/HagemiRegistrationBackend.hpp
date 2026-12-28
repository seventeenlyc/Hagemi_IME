#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <array>
#include <string>
#include <stdexcept>
#include "HagemiRegistrationObserver.hpp"

namespace hagemi::installer_registration_native {
using namespace hagemi::installer;
inline bool safe_path(const fs::path& p,bool file) {
  if (!p.is_absolute() || p.has_root_name()==false) return false;
  auto cur=p.root_path();
  const auto rel=p.relative_path();
  for (const auto& part: rel) {
    if (part==L"." || part==L".." || part.empty()) return false;
    cur/=part;
    const DWORD attr=GetFileAttributesW(cur.c_str());
    if (attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    if (cur==p && file) { if (attr&FILE_ATTRIBUTE_DIRECTORY) return false; }
    else if (!(attr&FILE_ATTRIBUTE_DIRECTORY)) return false;
  }
  return true;
}
inline bool correct_pe(const fs::path& p,Arch a,bool dll_image=true) {
  std::ifstream in(p,std::ios::binary);
  std::array<unsigned char,64> dos{};
  if (!in.read(reinterpret_cast<char*>(dos.data()),dos.size()) || dos[0]!='M'||dos[1]!='Z') return false;
  auto u32=[&](size_t n){ return DWORD(dos[n]) | DWORD(dos[n+1])<<8 | DWORD(dos[n+2])<<16 | DWORD(dos[n+3])<<24; };
  const DWORD off=u32(60);
  if (off<64 || off>1024*1024) return false;
  in.seekg(off);
  std::array<unsigned char,26> pe{};
  if (!in.read(reinterpret_cast<char*>(pe.data()),pe.size()) || pe[0]!='P'||pe[1]!='E'||pe[2]||pe[3]) return false;
  const unsigned machine=unsigned(pe[4]) | unsigned(pe[5])<<8;
  const unsigned magic=unsigned(pe[24]) | unsigned(pe[25])<<8;
  const unsigned flags=unsigned(pe[22]) | unsigned(pe[23])<<8;
  return bool(flags&0x2000)==dll_image && (a==Arch::x64 ? machine==0x8664&&magic==0x20b : machine==0x14c&&magic==0x10b);
}
inline fs::path system_directory(bool x86) {
  // This helper is exclusively x64 (enforced by wmain). Use the machine
  // Windows directory, not an inherited environment variable or a WOW64
  // directory API result, and select the fixed architecture suffix. The
  // same explicit two paths are exercised by the existing native smoke.
  wchar_t path[32768]{};
  const UINT len=GetSystemWindowsDirectoryW(path,32768);
  if (!len||len>=32768) throw std::runtime_error("Windows root unavailable");
  const fs::path root(std::wstring(path,len));
  if (!root.is_absolute() || !root.has_root_name())
    throw std::runtime_error("Windows root not absolute");
  return root/(x86?L"SysWOW64":L"System32");
}
// System executables can have Windows-managed reparse metadata (e.g.
// servicing/compression). Resolve the OS-supplied path through a handle,
// then require the exact canonical DOS path instead of accepting redirects.
inline bool verified_system_program(const fs::path& program) {
  HANDLE h=CreateFileW(program.c_str(),FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
  if (h==INVALID_HANDLE_VALUE) {
#ifdef HAGEMI_REGISTRATION_FIXTURE
    std::cerr<<"system program open error="<<GetLastError()<<'\n';
#endif
    return false;
  }
  wchar_t final_path[32768]{};
  const DWORD n=GetFinalPathNameByHandleW(h,final_path,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
  BY_HANDLE_FILE_INFORMATION info{};
  const bool valid=GetFileInformationByHandle(h,&info) &&
    !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
    n>0 && n<32768 && equal_path(std::wstring(final_path,n),L"\\\\?\\"+program.wstring());
  CloseHandle(h);
#ifdef HAGEMI_REGISTRATION_FIXTURE
  if (!valid) std::cerr<<"system executable canonical path verification failed\n";
#endif
  return valid;
}
inline std::wstring getenv_w(const wchar_t* name) {
  wchar_t buf[32768]{}; auto n=GetEnvironmentVariableW(name,buf,32768);
  if (!n||n>=32768) return {};
  return std::wstring(buf,n);
}
// Serialize all helper transactions for this product across architectures
// and Windows sessions. A crashed owner needs explicit recovery, not a retry.
struct RegistrationLock {
  HANDLE h = nullptr;
  bool acquired = false;
  RegistrationLock() {
    // Win32 mutex acquisition is recursive on the owning thread. Reject
    // that second acquisition: every product registration session must
    // have exactly one owner, even within a single process.
    if (local_acquired_) return;
    h = CreateMutexW(nullptr,FALSE,L"Global\\HagemiIME-Registration-EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6");
    if (!h) return;
    DWORD rc = WaitForSingleObject(h,0);
    acquired = rc == WAIT_OBJECT_0;
    if (acquired) local_acquired_=true;
    if (rc == WAIT_ABANDONED) ReleaseMutex(h);
  }
  ~RegistrationLock() { if (h) { if (acquired) { ReleaseMutex(h); local_acquired_=false; } CloseHandle(h); } }
  RegistrationLock(const RegistrationLock&) = delete;
  RegistrationLock& operator=(const RegistrationLock&) = delete;
 private:
  // RegistrationLock is thread-affine, like the underlying Win32 mutex.
  inline static thread_local bool local_acquired_=false;
};
class WindowsBackend final: public RegistrationBackend {
 public:
  explicit WindowsBackend(fs::path root): root_(std::move(root)), observer_(root_) {
    if (!safe_path(root_,false)) throw std::runtime_error("unsafe installation directory");
    for (auto a: {Arch::x64,Arch::x86})
      if (!safe_path(observer_.dll(a),true)||!correct_pe(observer_.dll(a),a)) throw std::runtime_error("unsafe or wrong-architecture product DLL");
  }
  Snapshot inspect() noexcept override {
    try {
      if (poisoned_) return {Ownership::unknown,Ownership::unknown,Profile::unknown};
      const Snapshot state=observer_.inspect();
#ifdef HAGEMI_REGISTRATION_FIXTURE
      std::cerr << "fixture inspect x64=" << static_cast<int>(state.x64)
                << " x86=" << static_cast<int>(state.x86)
                << " profile=" << static_cast<int>(state.profile) << '\n';
#endif
      return state;
    } catch (...) {return {Ownership::unknown,Ownership::unknown,Profile::unknown};}
  }
  #ifdef HAGEMI_REGISTRATION_FIXTURE
  unsigned fixture_failure_hits() const noexcept{return fixture_failure_hits_;}
  #endif
  bool register_owned(Arch a) noexcept override { return invoke(a,false); }
  bool unregister_owned(Arch a) noexcept override { return invoke(a,true); }
 private:
  fs::path root_;
  WindowsRegistrationObserver observer_;
  bool poisoned_=false;
#ifdef HAGEMI_REGISTRATION_FIXTURE
  unsigned fixture_failure_hits_=0;
#endif
  bool invoke(Arch a,bool unreg) noexcept {
    try {
      if (poisoned_||!safe_path(root_,false)||!safe_path(observer_.dll(a),true)||!correct_pe(observer_.dll(a),a)) return false;
      if (observer_.profile()==Profile::unknown) return false;
      const auto state=observer_.owner(a);
      if (state==Ownership::unknown||state==Ownership::foreign) return false;
      if (unreg&&state==Ownership::absent) return true;
      const auto other=observer_.owner(a==Arch::x64?Arch::x86:Arch::x64);
      if (other==Ownership::unknown||other==Ownership::foreign) return false;
#ifdef HAGEMI_REGISTRATION_FIXTURE
      if (!unreg && a==Arch::x86 && getenv_w(L"HAGEMI_REG_FIXTURE_FAIL_X86")==L"1") {
        if (other!=Ownership::owned) return false;
        ++fixture_failure_hits_;
        std::cerr << "fixture controlled x86 failure after x64 owned readback\n";
        return false;
      }
#endif
      const auto program=system_directory(a==Arch::x86)/L"regsvr32.exe";
      if (!verified_system_program(program)||!correct_pe(program,a,false)) {
#ifdef HAGEMI_REGISTRATION_FIXTURE
        std::wcerr << L"fixture rejected system regsvr32 path or architecture: "
                   << program.wstring() << L"\n";
#endif
        return false;
      }
      // Static arguments; no shell or extra user command. Inherited profile
      // selection is overwritten only in this short-lived helper.
      if (!SetEnvironmentVariableW(L"TEXTSERVICE_PROFILE",L"hans")) return false;
      auto cmd=L"\""+program.wstring()+L"\" /s "+(unreg?L"/u ":L"")+L"\""+observer_.dll(a).wstring()+L"\"";
      STARTUPINFOW si{}; si.cb=sizeof(si);
      PROCESS_INFORMATION pi{};
      if (!CreateProcessW(program.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
              nullptr,observer_.dll(a).parent_path().c_str(),&si,&pi)) {
#ifdef HAGEMI_REGISTRATION_FIXTURE
        std::cerr << "fixture CreateProcess failed error=" << GetLastError() << '\n';
#endif
        return false;
      }
      CloseHandle(pi.hThread);
      auto wait=WaitForSingleObject(pi.hProcess,45000);
      DWORD exit=1;
      if (wait==WAIT_OBJECT_0) {
        if (!GetExitCodeProcess(pi.hProcess,&exit)) exit=1;
      } else {
        // Do not retry after timeout; DLL code may still have partial effects.
        poisoned_=true;
        TerminateProcess(pi.hProcess,1);
        WaitForSingleObject(pi.hProcess,5000);
      }
      CloseHandle(pi.hProcess);
#ifdef HAGEMI_REGISTRATION_FIXTURE
      std::cerr << "fixture regsvr32 arch=" << (a==Arch::x64?"x64":"x86")
                << " unregister=" << unreg << " wait=" << wait
                << " exit=" << exit << '\n';
#endif
      return wait==WAIT_OBJECT_0&&exit==0;
    } catch (...) {return false;}
  }
};
} // namespace hagemi::installer_registration_native
#endif
