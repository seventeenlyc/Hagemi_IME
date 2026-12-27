#include "../src/installer_generation/windows_verify_generation.hpp"
#include <sddl.h>
#include <iostream>
#include <stdexcept>
namespace fs=std::filesystem;
using hagemi::installer_generation::VerifiedGeneration;
using hagemi::installer_root::detail::Handle;
void check(bool c,const char* m){if(!c)throw std::runtime_error(m);}
struct Descriptor {
  PSECURITY_DESCRIPTOR sd=nullptr;
  SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const wchar_t* s){
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(s,SDDL_REVISION_1,&sd,nullptr)!=FALSE,"SDDL");
    sa={static_cast<DWORD>(sizeof(sa)),sd,FALSE};
  }
  ~Descriptor(){if(sd)LocalFree(sd);}
  Descriptor(const Descriptor&)=delete;
};
std::wstring env(const wchar_t* key){
  const auto n=GetEnvironmentVariableW(key,nullptr,0);
  check(n>1&&n<32768,"missing hosted environment");
  std::wstring v(n,L'\0');auto got=GetEnvironmentVariableW(key,v.data(),n);
  check(got>0&&got<n,"environment changed");v.resize(got);return v;
}
void write(const fs::path& path,std::string_view bytes,DWORD disposition=CREATE_NEW){
  Descriptor d(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)");
  Handle h(CreateFileW(path.c_str(),GENERIC_WRITE,0,&d.sa,disposition,FILE_ATTRIBUTE_NORMAL,nullptr));
  check(h.valid(),"fixture create");
  DWORD n=0;check(WriteFile(h.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&n==bytes.size(),"fixture write");
}
constexpr std::string_view manifest="HAGEMI-GENERATION-1\n2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824\t5\tbin/sample.bin\n";
constexpr std::string_view manifest_sha="38f95bd7506a31dc6dd4d0dc9decacc8346129550752b500b0f855132112720c";
int main(){
  fs::path owned;
  try{
    check(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&
          env(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&env(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted only");
    const auto candidate=fs::path(env(L"RUNNER_TEMP"))/(L"hagemi-generation-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    check(CreateDirectoryW(candidate.c_str(),nullptr)!=FALSE,"fixture ownership");owned=candidate;
    Descriptor d(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)");
    const auto root=owned/L"generation", payload=root/L"bin"/L"sample.bin", mf=root/L"generation.manifest";
    check(CreateDirectoryW(root.c_str(),&d.sa)!=FALSE,"root");
    check(CreateDirectoryW((root/L"bin").c_str(),&d.sa)!=FALSE,"bin");
    write(payload,"hello");write(mf,manifest);
    {
      auto valid=VerifiedGeneration::open(root,manifest_sha);
      check(valid.has_value()&&valid->manifest().files.size()==1,"valid whole inventory");
      check(!VerifiedGeneration::open(root,std::string(64,'0')),"wrong manifest hash");
      Handle w(CreateFileW(payload.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
      check(!w.valid(),"held verified member writable");
      check(!MoveFileExW(payload.c_str(),(root/L"other.bin").c_str(),0),"held verified member movable");
    }
    const auto rejects=[&]{check(!VerifiedGeneration::open(root,manifest_sha),"invalid inventory accepted");};
    write(root/L"extra.bin","extra");rejects();check(fs::remove(root/L"extra.bin"),"extra remove");
    check(CreateDirectoryW((root/L"empty").c_str(),&d.sa)!=FALSE,"extra dir");rejects();check(fs::remove(root/L"empty"),"extra dir remove");
    check(CreateHardLinkW((root/L"extra.link").c_str(),payload.c_str(),nullptr)!=FALSE,"hard link");rejects();check(fs::remove(root/L"extra.link"),"link remove");
    const auto stream=fs::path(payload.wstring()+L":extra");
    write(stream,"alternate");rejects();check(DeleteFileW(stream.c_str())!=FALSE,"stream remove");
    write(payload,"HELLO",TRUNCATE_EXISTING);rejects();
    write(payload,"hello",TRUNCATE_EXISTING);check(fs::remove(payload),"missing remove");rejects();write(payload,"hello");
    write(mf,"changed",TRUNCATE_EXISTING);rejects();write(mf,manifest,TRUNCATE_EXISTING);
    check(VerifiedGeneration::open(root,manifest_sha).has_value(),"restored valid");
    fs::remove_all(owned);owned.clear();
    std::cout<<"actual generation manifest authentication input, byte hashes, exact inventory, hardlink, ADS and retained handles PASS\n";return 0;
  }catch(const std::exception& e){
    std::error_code ignored;if(!owned.empty())fs::remove_all(owned,ignored);
    std::cerr<<e.what()<<'\n';return 1;
  }
}
