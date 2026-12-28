#include "../src/installer_generation/windows_verify_generation.hpp"
#include <sddl.h>
#include <iostream>
#include <fstream>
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
std::string read_fixture(const fs::path& path){
  std::ifstream in(path,std::ios::binary);
  check(bool(in),"fixture stream");
  std::string bytes(1024*1024+1,'\0');
  in.read(bytes.data(),static_cast<std::streamsize>(bytes.size()));
  check(in.eof()&&!in.bad()&&in.gcount()>0&&in.gcount()<static_cast<std::streamsize>(bytes.size()),"fixture input bound");
  bytes.resize(static_cast<size_t>(in.gcount()));return bytes;
}
void cross_language(const fs::path& owned,Descriptor& d){
  using namespace hagemi::installer_generation;
  const auto source=fs::path(env(L"HAGEMI_GENERATION_FIXTURE_ROOT"));
  const auto sha_w=env(L"HAGEMI_GENERATION_FIXTURE_SHA");
  std::string sha;for(wchar_t c:sha_w){check(c<=127,"fixture digest ASCII");sha.push_back(static_cast<char>(c));}
  const auto bytes=read_fixture(source/L"generation.manifest");
  const auto model=parse_manifest(bytes);check(model.has_value()&&model->files.size()==3,"real audit report inventory");
  check(model->files[0].path=="Bin/X64/Sample.dll"&&model->files[1].path=="Bin/X86/Sample.dll"&&model->files[2].path=="Data/Nested/note.txt","canonical cross-language order");
  const auto target=owned/L"from-audit";
  check(CreateDirectoryW(target.c_str(),&d.sa)!=FALSE,"audit fixture generation");
  for(const auto& [_,member]:model->members)if(member.directory)
    check(CreateDirectoryW((target/win_detail::native_path(member.path)).c_str(),&d.sa)!=FALSE,"audit fixture directory");
  for(const auto& file:model->files){
    const auto relative=win_detail::native_path(file.path);
    write(target/relative,read_fixture(source/relative));
  }
  write(target/L"generation.manifest",bytes);
  check(VerifiedGeneration::open(target,sha).has_value(),"actual staging audit to native verification");
}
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
      hagemi::installer_payload::Digest digest{};
      check(hagemi::installer_payload::detail::parse(manifest_sha,digest),"fixture digest");
      check(hagemi::installer_generation::win_detail::authenticated_manifest(manifest,digest).has_value(),"authenticated parser buffer");
      auto changed=std::string(manifest);changed[changed.find("bin/sample")]='B';
      check(hagemi::installer_generation::parse_manifest(changed).has_value()&&
            !hagemi::installer_generation::win_detail::authenticated_manifest(changed,digest),"different valid parser bytes accepted");
    }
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
    check(CreateHardLinkW((owned/L"outside.link").c_str(),payload.c_str(),nullptr)!=FALSE,"external hard link");rejects();check(fs::remove(owned/L"outside.link"),"link remove");
    for(const auto& path:{payload,mf,root,root/L"bin"}){
      const auto stream=fs::path(path.wstring()+L":extra");
      write(stream,"alternate");rejects();check(DeleteFileW(stream.c_str())!=FALSE,"stream remove");
    }
    {
      Descriptor loose(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;BU)");
      const auto bin=root/L"bin";
      check(SetFileSecurityW(bin.c_str(),DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,loose.sd)!=FALSE,"relax directory ACL");
      rejects();
      check(SetFileSecurityW(bin.c_str(),DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,d.sd)!=FALSE,"restore directory ACL");
    }
    {
      const auto junction=fs::path(env(L"HAGEMI_GENERATION_JUNCTION"));
      const auto target=fs::path(env(L"HAGEMI_GENERATION_JUNCTION_TARGET"));
      const auto sentinel=target.parent_path()/L"sentinel.txt";
      check(target.filename()==L"outside"&&junction.filename()==L"junction"&&
            target.parent_path()==junction.parent_path()&&target.parent_path().parent_path()==fs::path(env(L"RUNNER_TEMP"))&&
            target.parent_path().filename().wstring().find(L"hagemi-gen-input-")==0,"unexpected isolated fixture paths");
      const auto attr=GetFileAttributesW(junction.c_str());
      const auto target_attr=GetFileAttributesW(target.c_str());
      check(attr!=INVALID_FILE_ATTRIBUTES&&(attr&FILE_ATTRIBUTE_REPARSE_POINT)&&
            target_attr!=INVALID_FILE_ATTRIBUTES&&(target_attr&FILE_ATTRIBUTE_DIRECTORY)&&
            !(target_attr&FILE_ATTRIBUTE_REPARSE_POINT),"fixture junction");
      // Match the real bin's contents and ACL, so an inventory mismatch is
      // not an alternative explanation for rejecting the substituted junction.
      check(fs::is_empty(target),"unexpected junction target contents");
      check(SetFileSecurityW(target.c_str(),OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,d.sd)!=FALSE,"protect junction target");
      write(target/L"sample.bin","hello");
      check(read_fixture(sentinel)=="junction-safe"&&read_fixture(target/L"sample.bin")=="hello","before junction sentinel and file");
      check(MoveFileExW((root/L"bin").c_str(),(owned/L"real-bin").c_str(),0)!=FALSE,"park fixture bin");
      check(MoveFileExW(junction.c_str(),(root/L"bin").c_str(),0)!=FALSE,"install fixture junction");
      rejects();
      check(MoveFileExW((root/L"bin").c_str(),junction.c_str(),0)!=FALSE,"return fixture junction");
      check(MoveFileExW((owned/L"real-bin").c_str(),(root/L"bin").c_str(),0)!=FALSE,"restore fixture bin");
      check(read_fixture(sentinel)=="junction-safe"&&read_fixture(target/L"sample.bin")=="hello","after junction sentinel and file");
      check(fs::remove(target/L"sample.bin"),"remove fixture target file for repeat");
    }
    write(payload,"HELLO",TRUNCATE_EXISTING);rejects();
    write(payload,"hello",TRUNCATE_EXISTING);check(fs::remove(payload),"missing remove");rejects();write(payload,"hello");
    write(mf,"changed",TRUNCATE_EXISTING);rejects();write(mf,manifest,TRUNCATE_EXISTING);
    check(VerifiedGeneration::open(root,manifest_sha).has_value(),"restored valid");
    cross_language(owned,d);
    fs::remove_all(owned);owned.clear();
    std::cout<<"actual generation manifest authentication input, byte hashes, exact inventory, hardlink, ADS and retained handles PASS\n";return 0;
  }catch(const std::exception& e){
    std::error_code ignored;
    if(!owned.empty()){
      const auto link=owned/L"generation"/L"bin";
      const auto attr=GetFileAttributesW(link.c_str());
      // Never recurse through the moved outside fixture junction on failure.
      if(attr!=INVALID_FILE_ATTRIBUTES&&(attr&FILE_ATTRIBUTE_REPARSE_POINT)){
        if(!RemoveDirectoryW(link.c_str())){std::cerr<<"fixture junction cleanup blocked\n";return 1;}
      }
      fs::remove_all(owned,ignored);
    }
    std::cerr<<e.what()<<'\n';return 1;
  }
}
