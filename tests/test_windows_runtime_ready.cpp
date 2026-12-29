#include "../src/installer_session/windows_runtime_ready_store.hpp"
#include <sddl.h>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs=std::filesystem;
using namespace hagemi::install_journal;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::Handle;
namespace rr=hagemi::installer_session::runtime_ready;
namespace store=hagemi::installer_session::runtime_ready_store;
namespace {
void require(bool yes,const char* message){if(!yes)throw std::runtime_error(message);}
std::wstring env(const wchar_t* name){
  wchar_t value[32768]{};const auto n=GetEnvironmentVariableW(name,value,32768);
  require(n>0&&n<32768,"runner environment missing");return std::wstring(value,n);
}
struct Descriptor{
  PSECURITY_DESCRIPTOR sd=nullptr;
  SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const wchar_t* value){
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(value,SDDL_REVISION_1,&sd,nullptr)!=FALSE,"fixture descriptor");
    sa={static_cast<DWORD>(sizeof(sa)),sd,FALSE};
  }
  ~Descriptor(){if(sd)LocalFree(sd);}
};
void make_file(const fs::path& path,const wchar_t* acl,std::string_view content){
  Descriptor d(acl);
  Handle h(CreateFileW(path.c_str(),GENERIC_WRITE,0,&d.sa,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  require(h.valid(),"fixture file create");
  DWORD count=0;
  require(WriteFile(h.value,content.data(),static_cast<DWORD>(content.size()),&count,nullptr)&&count==content.size(),"fixture file write");
}
}
int wmain(int argc,wchar_t**){
  fs::path owned;
  try{
    require(argc==1&&env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&
            env(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
            env(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted fixture only");
    const auto scratch=fs::path(env(L"RUNNER_TEMP"))/
      (L"hagemi-runtime-ready-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    require(CreateDirectoryW(scratch.c_str(),nullptr)!=FALSE,"fresh scratch");owned=scratch;
    const auto root=scratch/L"product";
    Descriptor d(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)");
    require(CreateDirectoryW(root.c_str(),&d.sa)!=FALSE,"protected fixture root");
    make_file(root/L"hagemi-install.lock",L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)","");
    const std::string a(64,'a'),b(64,'b'),nonce(32,'c');
    const Record committed{Operation::fresh,Direction::forward,Phase::committed,2,nonce,"-",a};
    const Record removed{Operation::remove,Direction::forward,Phase::committed,2,nonce,a,"-"};
    const auto marker=root/L"runtime-ready.v1",temp=root/L"runtime-ready.v1.tmp";
    {
      auto lease=InstallLease::try_acquire(root);require(bool(lease),"protected fixture lease");
      require(store::read(*lease).state==rr::ReadState::absent,"marker must start absent");
      // The digest observations are deliberately synthetic for this bounded
      // actual OS store/ACL/handle test, not a real registered generation.
      require(!store::publish(*lease,committed,DigestSnapshot{a,"-",b,a}),"dirty terminal published");
      require(store::publish(*lease,committed,DigestSnapshot{a,"-","-",a}),"terminal publish");
      auto got=store::read(*lease);
      require(got.state==rr::ReadState::present&&got.record&&rr::matches(*got.record,a),"exact published digest");
      require(store::publish(*lease,committed,DigestSnapshot{a,"-","-",a}),"idempotent publish");
      require(!store::invalidate(*lease,b),"wrong digest invalidated");
      {
        Handle reader(CreateFileW(marker.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        require(reader.valid(),"actual read handle");
        require(hagemi::installer_session::runtime_guard_detail::read_ready(reader.value).has_value(),"held exact marker");
        require(!store::invalidate(*lease,a),"busy ordinary-style read did not block invalidation");
      }
      const auto alias=root/L"marker-alias";
      require(CreateHardLinkW(alias.c_str(),marker.c_str(),nullptr)!=FALSE,"alias creation");
      require(store::read(*lease).state==rr::ReadState::blocked,"hardlink marker accepted");
      require(!store::invalidate(*lease,a),"hardlinked marker deleted");
      require(DeleteFileW(alias.c_str())!=FALSE,"alias cleanup");
      require(store::invalidate(*lease,a),"matching invalidation");
      require(store::read(*lease).state==rr::ReadState::absent,"invalidation readback");
      require(store::publish(*lease,removed,DigestSnapshot{"-","-","-","-"}),"removed terminal absent");
      make_file(temp,L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)","stale fixture");
      require(store::read(*lease).state==rr::ReadState::blocked,"stale temp ignored");
      require(!store::publish(*lease,committed,DigestSnapshot{a,"-","-",a}),"stale temp overwritten");
      require(!store::invalidate(*lease,a),"stale temp treated as absence");
      require(DeleteFileW(temp.c_str())!=FALSE,"owned temp cleanup");
      make_file(marker,L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)","malformed fixture");
      require(store::read(*lease).state==rr::ReadState::blocked,"malformed marker accepted");
      require(!store::publish(*lease,committed,DigestSnapshot{a,"-","-",a}),"malformed marker overwritten");
      require(!store::invalidate(*lease,a),"malformed marker deleted");
      require(DeleteFileW(marker.c_str())!=FALSE,"owned fixture marker cleanup");
      const auto canonical=rr::encode({a});require(bool(canonical),"fixture marker bytes");
      make_file(marker,L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)",*canonical);
      require(store::read(*lease).state==rr::ReadState::blocked,"admin-only matching marker accepted");
      require(!store::publish(*lease,committed,DigestSnapshot{a,"-","-",a}),"admin-only marker treated as ready");
      require(!store::invalidate(*lease,a),"admin-only marker silently removed");
      require(DeleteFileW(marker.c_str())!=FALSE,"owned admin-only marker cleanup");
    }
    fs::remove_all(owned);owned.clear();
    std::cout<<"Actual protected readiness store, held-read invalidation refusal, exact readback, hardlink/stale/malformed rejection PASS (synthetic digest observations)\n";
    return 0;
  }catch(const std::exception& e){
    std::error_code ec;if(!owned.empty())fs::remove_all(owned,ec);
    std::cerr<<e.what()<<'\n';return 1;
  }
}
