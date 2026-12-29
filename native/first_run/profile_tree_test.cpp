#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include "../HagemiRegistrationObserver.hpp"
#include "installer_session/windows_runtime_ready_guard.hpp"
#include "ordinary_runtime.hpp"
// Hosted fixture only: this executable is not a production payload member.
int wmain(int argc,wchar_t** argv){
  if(argc==2&&std::wstring_view(argv[1])==L"--hold"){Sleep(60000);return 0;}
  if(argc==4&&std::wstring_view(argv[1])==L"--gate"){
    first_run::UserTree tree{std::filesystem::path(argv[2]),std::filesystem::path(argv[2]),{}};
    return first_run::deploy_preflight(std::filesystem::path(argv[3]),tree,
        L"\\\\.\\pipe\\HagemiHostedProfileTreeFixture-"+
        std::to_wstring(GetCurrentProcessId()))?0:3;
  }
  if(argc!=2)return 2;
  return first_run::profile_tree_safe(std::filesystem::path(argv[1]))?0:3;
}
