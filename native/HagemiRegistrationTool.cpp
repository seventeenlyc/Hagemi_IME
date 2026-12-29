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
#include "HagemiRegistrationBackend.hpp"
#include "installer_registration/registration_transaction.hpp"

namespace {
using namespace hagemi::installer;
namespace fs = std::filesystem;
using namespace hagemi::installer_registration_native;
fs::path known_program_files() {
  PWSTR raw=nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64,KF_FLAG_DEFAULT,nullptr,&raw))||!raw)
    throw std::runtime_error("Program Files x64 not available");
  fs::path result(raw); CoTaskMemFree(raw); return result;
}
fs::path module_path() {
  wchar_t buf[32768]{}; auto n=GetModuleFileNameW(nullptr,buf,32768);
  if (!n||n>=32768) throw std::runtime_error("module path unavailable");
  return fs::path(std::wstring(buf,n));
}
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
    std::wstring verb=argv[1];
    bool active_layout=false,first_run=false;
#ifdef HAGEMI_REGISTRATION_FIXTURE
    // Only the hosted, disposable fixture can exercise the active slot.
    // No arbitrary path or production registration activation is accepted.
    if(verb==L"observe-first-run"){active_layout=true;first_run=true;verb=L"status";}
    else if(verb==L"observe-active"){active_layout=true;verb=L"status";}
    else if(verb==L"register-active"){active_layout=true;verb=L"register";}
    else if(verb==L"unregister-active"){active_layout=true;verb=L"unregister";}
#endif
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
    if(active_layout) root/=L"active";
    if(first_run){
      using FirstRun=WindowsRegistrationObserver::FirstRunRegistration;
      const auto state=WindowsRegistrationObserver(root).inspect_first_run();
      const char* result=state==FirstRun::registered_disabled?"registered_disabled":
          state==FirstRun::registered_no_override?"registered_no_override":"unknown";
      std::cout<<result<<'\n';
      return state==FirstRun::unknown?66:0;
    }
    if (verb==L"status") {
      // Legacy status retains its original full DLL preflight. The new
      // fixture observation is explicitly registry-only, including absence
      // when the generation directory does not yet exist.
      const auto s=active_layout?WindowsRegistrationObserver(root).inspect():WindowsBackend(root).inspect();
      std::cout<<"{\"x64\":\""<<name(s.x64)<<"\",\"x86\":\""<<name(s.x86)<<"\",\"profile\":\""<<name(s.profile)<<"\"}\n";
      return s.registered()||s.absent()?0:66;
    }
    WindowsBackend backend(root);
    RegistrationLock lock;
    if (!lock.acquired) {std::cerr<<"registration transaction locked or abandoned\n";return 65;}
    const auto result=transact(backend,verb==L"register"?Request::install:Request::uninstall);
    std::cout<<"{\"result\":\""<<name(result)<<"\"}\n";
    return result==Result::applied||result==Result::unchanged?0:67;
  } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 65;}
}
