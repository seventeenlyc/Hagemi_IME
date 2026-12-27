#include "../src/installer_root/windows_install_lease.hpp"
#include <sddl.h>
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs=std::filesystem;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::Handle;
namespace {
void require(bool c,const char* s) { if(!c) throw std::runtime_error(s); }
std::wstring env(const wchar_t* k) {
  wchar_t v[32768]{};const auto n=GetEnvironmentVariableW(k,v,32768);
  require(n>0&&n<32768,"runner environment missing");return std::wstring(v,n);
}
struct Descriptor {
  PSECURITY_DESCRIPTOR sd=nullptr;
  SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const wchar_t* s) {
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(s,SDDL_REVISION_1,&sd,nullptr)!=FALSE,"SDDL");
    sa={sizeof(sa),sd,FALSE};
  }
  ~Descriptor() { if(sd) LocalFree(sd); }
};
bool create_scratch(const fs::path& candidate,fs::path& owned) {
  if(!owned.empty()||!CreateDirectoryW(candidate.c_str(),nullptr)) return false;
  owned=candidate;return true;
}
void root_dir(const fs::path& p) {
  Descriptor d(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)");
  require(CreateDirectoryW(p.c_str(),&d.sa)!=FALSE,"root creation");
}
void lock_file(const fs::path& p,bool loose=false) {
  Descriptor d(loose?L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GW;;;BU)":
                      L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)");
  Handle h(CreateFileW(p.c_str(),GENERIC_WRITE,0,&d.sa,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  require(h.valid(),"lock creation");
}
DWORD child(const fs::path& root,const wchar_t* mode) {
  wchar_t exe[32768]{};
  const auto n=GetModuleFileNameW(nullptr,exe,32768);
  require(n>0&&n<32768,"exe path");
  std::wstring cmd=L"\""+std::wstring(exe,n)+L"\" "+mode+L" \""+root.wstring()+L"\"";
  STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
  require(CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process)!=FALSE,"child start");
  Handle ph(process.hProcess),th(process.hThread);
  if(WaitForSingleObject(ph.value,15000)!=WAIT_OBJECT_0) {
    TerminateProcess(ph.value,99);WaitForSingleObject(ph.value,5000);
    throw std::runtime_error("child timeout");
  }
  DWORD code=99;require(GetExitCodeProcess(ph.value,&code)!=FALSE,"child result");return code;
}
}
int wmain(int argc,wchar_t** argv) {
  fs::path scratch;
  try {
    require(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&
            env(L"RUNNER_ENVIRONMENT")==L"github-hosted","hosted runner only");
    if(argc==3) {
      auto lease=InstallLease::try_acquire(argv[2]);
      if(std::wstring(argv[1])==L"probe") return lease?10:11;
      if(std::wstring(argv[1])==L"abandon"&&lease) ExitProcess(12); // no destructor
      return 13;
    }
    require(argc==1,"unexpected args");
    const auto candidate=fs::path(env(L"RUNNER_TEMP"))/(L"hagemi-install-lease-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    require(create_scratch(candidate,scratch),"fresh scratch");
    const auto collision=scratch/L"collision";
    require(CreateDirectoryW(collision.c_str(),nullptr)!=FALSE,"collision fixture");
    const auto sentinel=collision/L"sentinel";
    {std::ofstream out(sentinel,std::ios::binary);out<<"must survive";require(bool(out),"sentinel write");}
    fs::path borrowed;
    require(!create_scratch(collision,borrowed)&&borrowed.empty(),"collision took cleanup ownership");
    {std::ifstream in(sentinel,std::ios::binary);std::string value;std::getline(in,value);
     require(value=="must survive","collision sentinel changed");}
    const auto root=scratch/L"product";
    root_dir(root);const auto path=root/L"hagemi-install.lock";
    require(!InstallLease::try_acquire(root),"missing lock accepted");
    require(!fs::exists(path),"guard created lock");
    lock_file(path,true);
    require(!InstallLease::try_acquire(root),"loose lock accepted");
    require(DeleteFileW(path.c_str())!=FALSE,"loose lock cleanup");
    lock_file(path);
    const auto alias=root/L"alias";
    require(CreateHardLinkW(alias.c_str(),path.c_str(),nullptr)!=FALSE,"hardlink creation");
    require(!InstallLease::try_acquire(root),"hardlinked lock accepted");
    require(DeleteFileW(alias.c_str())!=FALSE,"hardlink cleanup");
    {
      auto owner=InstallLease::try_acquire(root);
      require(owner.has_value(),"first lock refused");
      require(!InstallLease::try_acquire(root),"second same-process lock acquired");
      require(child(root,L"probe")==11,"second process acquired exclusive lock");
      auto moved=std::move(*owner);
      owner.reset();
      require(child(root,L"probe")==11,"move released lock prematurely");
      require(!MoveFileExW(path.c_str(),(root/L"moved").c_str(),0),"locked file renamed");
    }
    require(child(root,L"probe")==10,"normal release did not unlock");
    require(child(root,L"abandon")==12,"abandon child failed");
    require(child(root,L"probe")==10,"process exit did not unlock");
    require(fs::file_size(path)==0,"lock bytes changed");
    fs::remove_all(scratch);
    std::cout<<"Actual installer lease: contended process, move, exit and invalid lock refusal PASS\n";
    return 0;
  } catch(const std::exception& e) {
    std::error_code ec;if(!scratch.empty())fs::remove_all(scratch,ec);
    std::cerr<<e.what()<<'\n';return 1;
  }
}
