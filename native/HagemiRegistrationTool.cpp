// Installer-owned native registration helper. No administrator elevation,
// installation, service start, data deletion or arbitrary DLL command.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <msctf.h>
#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <array>
#include <vector>
#include <string>
#include <system_error>
#include <stdexcept>
#include "HagemiProductIdentity.hpp"
#include "installer_registration/registration_transaction.hpp"

namespace {
using namespace hagemi::installer;
namespace fs = std::filesystem;
struct Key {
  HKEY h{};
  ~Key() { if (h) RegCloseKey(h); }
  Key()=default; Key(const Key&)=delete; Key& operator=(const Key&)=delete;
};
std::wstring guid_text(const GUID& id) {
  wchar_t s[40]{};
  if (StringFromGUID2(id,s,40)!=39) throw std::runtime_error("GUID conversion failed");
  return s;
}
bool equal_path(const std::wstring& a,const std::wstring& b) noexcept {
  return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
bool missing(LONG rc) { return rc==ERROR_FILE_NOT_FOUND || rc==ERROR_PATH_NOT_FOUND; }
bool safe_path(const fs::path& p,bool file) {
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
bool correct_pe(const fs::path& p,Arch a,bool dll_image=true) {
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
std::wstring value(HKEY key,LPCWSTR name,bool& ok) {
  DWORD type=0, bytes=0;
  LONG rc=RegQueryValueExW(key,name,nullptr,&type,nullptr,&bytes);
  if (rc!=ERROR_SUCCESS || type!=REG_SZ || bytes<sizeof(wchar_t) ||
      bytes%sizeof(wchar_t) || bytes>65536) {ok=false;return {};}
  std::vector<wchar_t> out(bytes/sizeof(wchar_t));
  const DWORD expected=bytes;
  rc=RegQueryValueExW(key,name,nullptr,&type,reinterpret_cast<BYTE*>(out.data()),&bytes);
  if (rc!=ERROR_SUCCESS||type!=REG_SZ||bytes!=expected||out.back()!=L'\0') {ok=false;return {};}
  for (size_t i=0;i+1<out.size();++i) if (!out[i]) {ok=false;return {};}
  return std::wstring(out.data(),out.size()-1);
}
fs::path known_program_files() {
  PWSTR raw=nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64,KF_FLAG_DEFAULT,nullptr,&raw))||!raw)
    throw std::runtime_error("Program Files x64 not available");
  fs::path result(raw); CoTaskMemFree(raw); return result;
}
fs::path system_directory(bool x86) {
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
bool verified_system_program(const fs::path& program) {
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
std::wstring getenv_w(const wchar_t* name) {
  wchar_t buf[32768]{}; auto n=GetEnvironmentVariableW(name,buf,32768);
  if (!n||n>=32768) return {};
  return std::wstring(buf,n);
}
fs::path module_path() {
  wchar_t buf[32768]{}; auto n=GetModuleFileNameW(nullptr,buf,32768);
  if (!n||n>=32768) throw std::runtime_error("module path unavailable");
  return fs::path(std::wstring(buf,n));
}
// Serialize all helper transactions for this product across architectures
// and Windows sessions. A crashed owner needs explicit recovery, not a retry.
struct RegistrationLock {
  HANDLE h = nullptr;
  bool acquired = false;
  RegistrationLock() {
    h = CreateMutexW(nullptr,FALSE,L"Global\\HagemiIME-Registration-EEC3C6B3-7C86-57A7-8802-0D3AB2803AE6");
    if (!h) return;
    DWORD rc = WaitForSingleObject(h,0);
    acquired = rc == WAIT_OBJECT_0;
    if (rc == WAIT_ABANDONED) ReleaseMutex(h);
  }
  ~RegistrationLock() { if (h) { if (acquired) ReleaseMutex(h); CloseHandle(h); } }
  RegistrationLock(const RegistrationLock&) = delete;
  RegistrationLock& operator=(const RegistrationLock&) = delete;
};
template<std::size_t N>
bool exact_subkeys(HKEY key,const std::array<std::wstring,N>& allowed) {
  std::array<bool,N> seen{};
  for (DWORD i=0;i<=N;++i) {
    wchar_t name[256]{};
    DWORD len=256;
    const LONG rc=RegEnumKeyExW(key,i,name,&len,nullptr,nullptr,nullptr,nullptr);
    if (rc==ERROR_NO_MORE_ITEMS) {
      for (bool found:seen) if (!found) return false;
      return true;
    }
    if (rc!=ERROR_SUCCESS) return false;
    const std::wstring actual(name,len);
    bool match=false;
    for (std::size_t j=0;j<N;++j) {
      if (!seen[j]&&equal_path(actual,allowed[j])) {seen[j]=true;match=true;break;}
    }
    if (!match) {
#ifdef HAGEMI_REGISTRATION_FIXTURE
      std::wcerr<<L"fixture unexpected TIP subkey: "<<actual<<L'\n';
#endif
      return false;
    }
  }
  return false;
}
// Weasel RegisterProfiles registers all five Chinese locales even when
// only hans is enabled. The hosted registry readback confirms this exact
// set in both views. No other language or profile GUID is owned.
const std::array<std::wstring,5> supported_languages{
    L"0x00000404",L"0x00000804",L"0x00000c04",L"0x00001004",L"0x00001404"};
class WindowsBackend final: public RegistrationBackend {
 public:
  explicit WindowsBackend(fs::path root): root_(std::move(root)),
    cls_(L"Software\\Classes\\CLSID\\" + guid_text(hagemi::identity::kTextService)),
    tip_(L"Software\\Microsoft\\CTF\\TIP\\" + guid_text(hagemi::identity::kTextService)) {
    if (!safe_path(root_,false)) throw std::runtime_error("unsafe installation directory");
    for (auto a: {Arch::x64,Arch::x86})
      if (!safe_path(dll(a),true)||!correct_pe(dll(a),a)) throw std::runtime_error("unsafe or wrong-architecture product DLL");
  }
  Snapshot inspect() noexcept override {
    try {
      if (poisoned_) return {Ownership::unknown,Ownership::unknown,Profile::unknown};
      const Snapshot state{owner(Arch::x64),owner(Arch::x86),profile()};
#ifdef HAGEMI_REGISTRATION_FIXTURE
      std::cerr << "fixture inspect x64=" << static_cast<int>(state.x64)
                << " x86=" << static_cast<int>(state.x86)
                << " profile=" << static_cast<int>(state.profile) << '\n';
#endif
      return state;
    } catch (...) {return {Ownership::unknown,Ownership::unknown,Profile::unknown};}
  }
  bool register_owned(Arch a) noexcept override { return invoke(a,false); }
  bool unregister_owned(Arch a) noexcept override { return invoke(a,true); }
 private:
  fs::path root_;
  std::wstring cls_,tip_;
  bool poisoned_=false;
  fs::path dll(Arch a) const {
    return root_ / (a==Arch::x64?L"x64":L"x86") / (a==Arch::x64?L"HagemiIMEx64.dll":L"HagemiIME.dll");
  }
  static REGSAM view(Arch a) { return a==Arch::x64?KEY_WOW64_64KEY:KEY_WOW64_32KEY; }
  Ownership owner(Arch a) {
    Key shadow;
    const LONG user=RegOpenKeyExW(HKEY_CURRENT_USER,cls_.c_str(),0,KEY_READ|view(a),&shadow.h);
    if (user==ERROR_SUCCESS) return Ownership::foreign;
    if (!missing(user)) return Ownership::unknown;
    Key k;
    const LONG rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,cls_.c_str(),0,KEY_READ|view(a),&k.h);
    if (missing(rc)) return Ownership::absent;
    if (rc!=ERROR_SUCCESS) return Ownership::unknown;
    Key server;
    if (RegOpenKeyExW(k.h,L"InprocServer32",0,KEY_READ|view(a),&server.h)!=ERROR_SUCCESS)
      return Ownership::unknown;
    bool ok=true;
    const auto path=value(server.h,nullptr,ok);
    if (!ok) return Ownership::unknown;
    if (!equal_path(path,dll(a).wstring())) return Ownership::foreign;
    const auto model=value(server.h,L"ThreadingModel",ok);
    return ok&&model==L"Apartment"?Ownership::owned:Ownership::unknown;
  }
  Profile profile() {
    bool present64=false, present86=false;
    for (auto hive: {HKEY_LOCAL_MACHINE,HKEY_CURRENT_USER}) for (auto a:{Arch::x64,Arch::x86}) {
      Key k;
      const auto rc=RegOpenKeyExW(hive,tip_.c_str(),0,KEY_READ|view(a),&k.h);
      if (rc==ERROR_SUCCESS) {
        // DllUnregisterServer removes the whole product TIP subtree. A
        // user shadow or an unexpected language/profile must halt that path.
        if (hive==HKEY_CURRENT_USER) {
#ifdef HAGEMI_REGISTRATION_FIXTURE
          std::cerr<<"fixture rejected current-user TIP tree in view "<<(a==Arch::x64?"64":"32")<<'\n';
#endif
          return Profile::unknown;
        }
        Key languages;
        const LONG lr=RegOpenKeyExW(k.h,L"LanguageProfile",0,KEY_READ|view(a),&languages.h);
        if (lr!=ERROR_SUCCESS || !exact_subkeys(languages.h,supported_languages))
          return Profile::unknown;
        const std::array<std::wstring,1> expected_profile{guid_text(hagemi::identity::kProfile)};
        for (const auto& language_name:supported_languages) {
          Key language;
          if (RegOpenKeyExW(languages.h,language_name.c_str(),0,KEY_READ|view(a),&language.h)!=ERROR_SUCCESS ||
              !exact_subkeys(language.h,expected_profile)) return Profile::unknown;
          Key profile_key;
          if (RegOpenKeyExW(language.h,expected_profile[0].c_str(),0,KEY_READ|view(a),&profile_key.h)!=ERROR_SUCCESS ||
              !exact_subkeys(profile_key.h,std::array<std::wstring,0>{})) return Profile::unknown;
        }
        (a==Arch::x64 ? present64 : present86)=true;
      }
      else if (!missing(rc)) return Profile::unknown;
    }
    const auto visibility=profile_views(present64,present86);
#ifdef HAGEMI_REGISTRATION_FIXTURE
    std::cerr << "fixture machine TIP visibility 64=" << present64
              << " 32=" << present86 << '\n';
#endif
    if (visibility!=Profile::owned) return visibility;
    const auto& clsid=hagemi::identity::kTextService;
    const auto& profile_id=hagemi::identity::kProfile;
    for (int tries=0; tries<20; ++tries) {
      ITfInputProcessorProfileMgr* mgr=nullptr;
      auto hr=CoCreateInstance(CLSID_TF_InputProcessorProfiles,nullptr,CLSCTX_INPROC_SERVER,
        __uuidof(ITfInputProcessorProfileMgr),reinterpret_cast<void**>(&mgr));
      if (SUCCEEDED(hr)&&mgr) {
        TF_INPUTPROCESSORPROFILE p{};
        hr=mgr->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR,0x0804,clsid,profile_id,nullptr,&p);
        bool match=hr==S_OK&&p.dwProfileType==TF_PROFILETYPE_INPUTPROCESSOR&&p.langid==0x0804&&
            IsEqualGUID(p.clsid,clsid)&&IsEqualGUID(p.guidProfile,profile_id);
        if (!match) {
          IEnumTfInputProcessorProfiles* entries=nullptr;
          if (mgr->EnumProfiles(0,&entries)==S_OK&&entries) {
            for (int i=0;i<4096;++i) {
              ULONG n=0;
              if (entries->Next(1,&p,&n)!=S_OK||n!=1) break;
              if (p.dwProfileType==TF_PROFILETYPE_INPUTPROCESSOR&&p.langid==0x0804&&
                  IsEqualGUID(p.clsid,clsid)&&IsEqualGUID(p.guidProfile,profile_id)) {match=true;break;}
            }
            entries->Release();
          }
        }
        mgr->Release();
        if (match) return Profile::owned;
      }
      Sleep(200);
    }
    return Profile::unknown;
  }
  bool invoke(Arch a,bool unreg) noexcept {
    try {
      if (poisoned_||!safe_path(root_,false)||!safe_path(dll(a),true)||!correct_pe(dll(a),a)) return false;
      if (profile()==Profile::unknown) return false;
      const auto state=owner(a);
      if (state==Ownership::unknown||state==Ownership::foreign) return false;
      if (unreg&&state==Ownership::absent) return true;
      const auto other=owner(a==Arch::x64?Arch::x86:Arch::x64);
      if (other==Ownership::unknown||other==Ownership::foreign) return false;
#ifdef HAGEMI_REGISTRATION_FIXTURE
      if (!unreg && a==Arch::x86 && getenv_w(L"HAGEMI_REG_FIXTURE_FAIL_X86")==L"1") {
        if (other!=Ownership::owned) return false;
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
      auto cmd=L"\""+program.wstring()+L"\" /s "+(unreg?L"/u ":L"")+L"\""+dll(a).wstring()+L"\"";
      STARTUPINFOW si{}; si.cb=sizeof(si);
      PROCESS_INFORMATION pi{};
      if (!CreateProcessW(program.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,
              nullptr,dll(a).parent_path().c_str(),&si,&pi)) {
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
const char* name(Ownership y) {
 switch(y){case Ownership::absent:return "absent";case Ownership::owned:return "owned";case Ownership::foreign:return "foreign";default:return "unknown";}
}
const char* name(Profile y) {
 switch(y){case Profile::absent:return "absent";case Profile::owned:return "owned";default:return "unknown";}
}
const char* name(Result y) {
 switch(y){case Result::applied:return "applied";case Result::unchanged:return "unchanged";case Result::refused:return "refused";case Result::failed_restored:return "failed_restored";default:return "failed_not_restored";}
}
}
int wmain(int argc,wchar_t** argv) {
  try {
    if (argc!=2) return 64;
    const std::wstring verb=argv[1];
    if (verb!=L"register"&&verb!=L"unregister"&&verb!=L"status") return 64;
    if (sizeof(void*)!=8) return 65;
    const auto exe=module_path();
    fs::path root;
#ifdef HAGEMI_REGISTRATION_FIXTURE
    if (getenv_w(L"GITHUB_ACTIONS")!=L"true"||getenv_w(L"RUNNER_ENVIRONMENT")!=L"github-hosted"||
        getenv_w(L"GITHUB_REPOSITORY")!=L"seventeenlyc/Hagemi_IME"||
        getenv_w(L"HAGEMI_LOCAL_MOCK_PREVIEW")!=L"1") return 65;
    const fs::path temp=getenv_w(L"RUNNER_TEMP");
    root=exe.parent_path();
    if (temp.empty()||!equal_path(root.parent_path().wstring(),temp.wstring())||
        root.filename().wstring().rfind(L"hagemi-registration-",0)!=0||
        exe.filename()!=L"HagemiRegistrationFixture.exe") return 65;
#else
    // The installer-owned ACL, payload authenticity and transaction journal
    // are not integrated yet. Production mutation stays disabled in this slice.
    if (verb!=L"status") {std::cerr<<"production registration mutation disabled\n";return 65;}
    root=known_program_files()/L"HagemiIME";
    if (!equal_path(exe.wstring(),(root/L"HagemiRegistrationTool.exe").wstring())) return 65;
#endif
    if (!safe_path(exe,true)) return 65;
    const HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 65;
    struct Uninitialize { ~Uninitialize(){CoUninitialize();} } uninit;
    WindowsBackend backend(root);
    if (verb==L"status") {
      const auto s=backend.inspect();
      std::cout<<"{\"x64\":\""<<name(s.x64)<<"\",\"x86\":\""<<name(s.x86)<<"\",\"profile\":\""<<name(s.profile)<<"\"}\n";
      return s.registered()||s.absent()?0:66;
    }
    RegistrationLock lock;
    if (!lock.acquired) {std::cerr<<"registration transaction locked or abandoned\n";return 65;}
    const auto result=transact(backend,verb==L"register"?Request::install:Request::uninstall);
    std::cout<<"{\"result\":\""<<name(result)<<"\"}\n";
    return result==Result::applied||result==Result::unchanged?0:67;
  } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 65;}
}
