#include "../src/installer_payload/windows_payload_digest.hpp"
#include <sddl.h>
#include <iostream>
#include <stdexcept>
namespace fs=std::filesystem;
using hagemi::installer_root::ProtectedRoot;
using hagemi::installer_payload::verify_payload;
namespace {
void require(bool c,const char* m){if(!c) throw std::runtime_error(m);}
struct Descriptor {
  PSECURITY_DESCRIPTOR sd=nullptr;
  SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const wchar_t* s){
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(s,SDDL_REVISION_1,&sd,nullptr)!=FALSE,"SDDL");
    sa={static_cast<DWORD>(sizeof(sa)),sd,FALSE};
  }
  ~Descriptor(){if(sd) LocalFree(sd);}
  Descriptor(const Descriptor&)=delete;
};
std::wstring env(const wchar_t* key){
  const auto n=GetEnvironmentVariableW(key,nullptr,0);
  require(n>1&&n<32768,"missing isolated environment");
  std::wstring v(n,L'\0');
  auto got=GetEnvironmentVariableW(key,v.data(),n);
  require(got>0&&got<n,"environment changed");v.resize(got);return v;
}
constexpr char sha[]="a15e24f63f990b72c6c1ff171e2b0fafeecdc0cfb7213f502e967d8354b2bae4";
constexpr DWORD length=130001;
void write_payload(const fs::path& path,char fill,DWORD disposition) {
  Descriptor d(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)");
  hagemi::installer_root::detail::Handle h(CreateFileW(path.c_str(),GENERIC_WRITE,0,&d.sa,disposition,FILE_ATTRIBUTE_NORMAL,nullptr));
  require(h.valid(),"fixture create");
  std::vector<char> bytes(length,fill);DWORD n=0;
  require(WriteFile(h.value,bytes.data(),length,&n,nullptr)&&n==length,"fixture write");
}
}
int main(){
  fs::path workspace;
  try{
    require(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&
            env(L"RUNNER_ENVIRONMENT")==L"github-hosted","only hosted Windows fixture");
    const fs::path temp(env(L"RUNNER_TEMP"));
    const auto candidate=temp/(L"hagemi-digest-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    require(CreateDirectoryW(candidate.c_str(),nullptr)!=FALSE,"fresh fixture");
    workspace=candidate;
    Descriptor d(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)");
    const auto root=workspace/L"product",file=root/L"sample.bin";
    require(CreateDirectoryW(root.c_str(),&d.sa)!=FALSE,"protected directory");
    write_payload(file,'a',CREATE_NEW);
    {
      auto guard=ProtectedRoot::open(root);
      require(guard.has_value(),"protected root");
      require(!verify_payload(*guard,L"sample.bin",0,sha),"empty accepted");
      require(!verify_payload(*guard,L"sample.bin",hagemi::installer_payload::kMaxPayloadBytes+1,sha),"oversized accepted");
      require(!verify_payload(*guard,L"sample.bin",length,"ABC"),"bad digest accepted");
      require(!verify_payload(*guard,L"missing.bin",length,sha),"missing accepted");
      require(!verify_payload(*guard,L"..\\sample.bin",length,sha),"traversal accepted");
      require(!verify_payload(*guard,L"sample.bin",length-1,sha),"wrong size accepted");
      require(!verify_payload(*guard,L"sample.bin",length,std::string(64,'0')),"wrong digest accepted");
    }
    {
      auto guard=ProtectedRoot::open(root);
      require(guard.has_value(),"fresh protected root for success");
      require(verify_payload(*guard,L"sample.bin",length,sha),"actual multi-chunk SHA256 mismatch");
      require(verify_payload(*guard,L"sample.bin",length,sha),"repeat verification failed");
      hagemi::installer_root::detail::Handle writer(CreateFileW(file.c_str(),GENERIC_WRITE,
          FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
      require(!writer.valid(),"writer accepted after digest");
      require(!MoveFileExW(file.c_str(),(root/L"other.bin").c_str(),0),"rename accepted after digest");
    }
    write_payload(file,'b',TRUNCATE_EXISTING);
    {
      auto guard=ProtectedRoot::open(root);
      require(guard.has_value()&&!verify_payload(*guard,L"sample.bin",length,sha),"same-size replacement accepted");
    }
    fs::remove_all(workspace);
    std::cout<<"actual protected payload SHA256, size, invalid input, mutation and held handle PASS\n";
    return 0;
  }catch(const std::exception& e){
    std::error_code ignored;if(!workspace.empty())fs::remove_all(workspace,ignored);
    std::cerr<<e.what()<<'\n';return 1;
  }
}
