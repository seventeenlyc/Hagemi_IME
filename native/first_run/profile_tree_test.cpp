#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define HAGEMI_RUNTIME_GATE_TEST_ONLY
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include "../HagemiRegistrationObserver.hpp"
#include "installer_session/windows_runtime_ready_guard.hpp"
#include "ordinary_runtime.hpp"
// Hosted fixture only: this executable is not a production payload member.
int wmain(int argc,wchar_t** argv){
  if(argc==3&&std::wstring_view(argv[1])==L"--seed-fixture"){
    namespace gate=hagemi::runtime_gate;
    namespace fs=std::filesystem;
    const fs::path root(argv[2]);
    auto writer=gate::Gate::open_isolated_fixture(root);
    if(!writer||writer->try_acquire(gate::Role::maintenance)!=gate::Result::acquired)return 4;
    first_run::UserTree t{root,root/L"HagemiIME"/L"Rime",{}};
    if(!first_run::hold_dir(t,root)||!first_run::hold_dir(t,root/L"HagemiIME")||
       !first_run::make_dir(t,t.rime))return 4;
    const auto existing=t.rime/L"default.custom.yaml",fresh=t.rime/L"luna_pinyin.custom.yaml";
    {std::ofstream f(existing,std::ios::binary);f<<"user-owned";}
    // Competing service cannot acquire while this actual writer owns the resource.
    auto service=gate::Gate::open_isolated_fixture(root);
    if(!service||service->try_acquire(gate::Role::service)!=gate::Result::busy)return 4;
    if(!first_run::seed_defaults_locked(t,*writer)||!first_run::seed_defaults_locked(t,*writer))return 4;
    auto read=[](const fs::path& p){std::ifstream f(p,std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(f),{});};
    if(read(existing)!="user-owned"||read(fresh)!="patch:\n  switches/@2/reset: 1\n")return 4;
    if(!writer->release())return 4;
    if(first_run::seed_defaults_locked(t,*writer))return 4;
    if(service->try_acquire(gate::Role::service)!=gate::Result::acquired||!service->release())return 4;
    // A deliberately empty existing config is preserved.
    if(writer->try_acquire(gate::Role::maintenance)!=gate::Result::acquired)return 4;
    {std::ofstream f(existing,std::ios::binary|std::ios::trunc);}
    if(!first_run::seed_defaults_locked(t,*writer)||fs::file_size(existing)!=0)return 4;
    // Create both fresh defaults and verify exact LF UTF-8 bytes.
    if(!fs::remove(existing)||!first_run::seed_defaults_locked(t,*writer)||
       read(existing)!="patch:\n  ascii_composer/switch_key/Shift_L: commit_code\n  ascii_composer/switch_key/Shift_R: commit_code\n")return 4;
    if(!writer->release())return 4;
    std::cout<<"Native in-process seed exact bytes, missing-only and resource exclusion PASS\n";
    return 0;
  }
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
