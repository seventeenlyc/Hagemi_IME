#include "../src/installer_session/windows_installer_session.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
namespace fs=std::filesystem;
using namespace hagemi::installer_transaction;
using hagemi::installer_session::LeasedBackend;
using hagemi::installer_session::Effects;
using hagemi::installer_session::detail::Descriptor;
void check(bool c,const char* message){if(!c)throw std::runtime_error(message);}
std::wstring env(const wchar_t* key){
  const auto n=GetEnvironmentVariableW(key,nullptr,0);
  check(n>1&&n<32768,"missing hosted env");
  std::wstring v(n,L'\0');const auto k=GetEnvironmentVariableW(key,v.data(),n);
  check(k>0&&k<n,"environment changed");v.resize(k);return v;
}
void directory(const fs::path& path,bool protected_dir=true){
  Descriptor d;
  check(d.initialize(protected_dir?L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)":
    L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;BU)"),"descriptor");
  check(CreateDirectoryW(path.c_str(),&d.attributes)!=FALSE,"fixture directory");
}
void protected_file(const fs::path& path,std::string_view bytes,bool public_read=false){
  Descriptor d;check(d.initialize(public_read?L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)":
      L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)"),"file descriptor");
  hagemi::installer_root::detail::Handle h(CreateFileW(path.c_str(),GENERIC_WRITE,0,&d.attributes,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  check(h.valid(),"fixture file");
  DWORD n=0;if(!bytes.empty())check(WriteFile(h.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&n==bytes.size(),"fixture write");
}
struct FixtureEffects final : Effects {
  Snapshot state;
  unsigned count=0;
  explicit FixtureEffects(Operation op):state(*expected(op,0)){}
  std::optional<Snapshot> observe(const Record&) override{return state;}
  void apply(const Record& r,Step s) override{
    check(pending_step(r)==s&&r.phase==Phase::intent,"effect not journaled");
    const auto action=recover(r,state);
    check(action==Recovery::execute_forward||action==Recovery::execute_reverse,"unexpected effect");
    state=*expected(r.operation,r.direction==Direction::forward?r.completed+1:r.completed-1);++count;
  }
  void cleanup(const Record& r) override{
    check(r.phase==Phase::committed||r.phase==Phase::reverted,"cleanup before terminal");
    state.parked=state.staged=Image::absent;
  }
};
Record first(Operation op){return {op,Direction::forward,Phase::ready,0,std::string(32,'1'),
  op==Operation::fresh?"-":std::string(64,'2'),op==Operation::remove?"-":std::string(64,'3')};}
void drive(Backend& b){
  for(int i=0;i<40;++i){const auto result=advance(b);if(result==TickResult::done)return;check(result==TickResult::progressed,"transaction progress");}
  throw std::runtime_error("nonterminating transaction");
}
std::string read_text(const fs::path& p){std::ifstream f(p,std::ios::binary);return std::string(std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>{});}
void transaction(const fs::path& parent,Operation op,bool reverse){
  directory(parent);FixtureEffects effects(op);
  auto backend=LeasedBackend::open(parent,effects);check(bool(backend),"provision and acquire");
  const auto root=parent/L"HagemiIME";
  check(fs::file_size(root/L"hagemi-install.lock")==0,"lock bytes");
  check(!LeasedBackend::open(parent,effects),"second lease acquired");
  check(begin(*backend,first(op))==TickResult::progressed,"begin durable");
  bool direct_refused=false;
  try{backend->apply(first(op),*step_at(op,0));}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.count==0,"direct effect without intent accepted");
  direct_refused=false;
  try{backend->cleanup(first(op));}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused,"direct cleanup without terminal accepted");
  check(advance(*backend)==TickResult::progressed,"intent durable");
  check(advance(*backend)==TickResult::progressed,"fixture effect applied");
  // Close and reopen around a pending, already applied intent. The actual
  // record must survive; the synthetic effects state simulates the observer.
  backend.reset();backend=LeasedBackend::open(parent,effects);check(bool(backend),"reopen after interruption");
  const auto pending=backend->read();
  check(pending.record&&pending.record->phase==Phase::intent&&pending.record->completed==0,"persistent intent lost");
  if(reverse)check(request_rollback(*backend)==TickResult::progressed,"atomic rollback intent");
  backend.reset();backend=LeasedBackend::open(parent,effects);check(bool(backend),"reopen after rollback request");
  drive(*backend);
  const auto read=backend->read();
  check(read.record&&read.record->phase==(reverse?Phase::reverted:Phase::committed),"terminal record");
  const unsigned n=effects.count;
  check(advance(*backend)==TickResult::done&&effects.count==n,"terminal replay");
  backend.reset();
  // Only an externally loosened fixture journal is changed for this negative.
  Descriptor loose,strict;
  check(loose.initialize(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;BU)")&&
        strict.initialize(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)"),"negative ACL descriptor");
  const auto journal=root/L"journal.v1";
  const auto original=read_text(journal);
  check(SetFileSecurityW(journal.c_str(),DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,loose.memory.value)!=FALSE,"loosen journal");
  backend=LeasedBackend::open(parent,effects);check(bool(backend),"lease with loose journal");
  check(backend->read().status==ReadStatus::blocked&&advance(*backend)==TickResult::blocked&&effects.count==n,"loose journal accepted");
  backend.reset();
  check(SetFileSecurityW(journal.c_str(),DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,strict.memory.value)!=FALSE,"restore journal");
  check(read_text(journal)==original,"blocked journal mutated");
}
int main(){
  fs::path owned;
  try{
    check(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&env(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
          env(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted only");
    const auto candidate=fs::path(env(L"RUNNER_TEMP"))/(L"hagemi-session-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    check(CreateDirectoryW(candidate.c_str(),nullptr)!=FALSE,"fixture ownership");owned=candidate;
    transaction(owned/L"fresh",Operation::fresh,false);
    transaction(owned/L"upgrade",Operation::upgrade,true);
    transaction(owned/L"remove",Operation::remove,false);
    FixtureEffects effects(Operation::fresh);
    const auto loose=owned/L"loose-parent";directory(loose,false);
    check(!LeasedBackend::open(loose,effects)&&!fs::exists(loose/L"HagemiIME"),"unprotected parent mutated");
    const auto existing=owned/L"existing";directory(existing);directory(existing/L"HagemiIME");
    protected_file(existing/L"HagemiIME"/L"sentinel","keep");
    check(!LeasedBackend::open(existing,effects)&&!fs::exists(existing/L"HagemiIME"/L"hagemi-install.lock"),"nonempty orphan provisioned");
    check(read_text(existing/L"HagemiIME"/L"sentinel")=="keep","orphan modified");
    const auto public_lock=owned/L"public-lock";directory(public_lock);directory(public_lock/L"HagemiIME");
    protected_file(public_lock/L"HagemiIME"/L"hagemi-install.lock","",true);
    check(!LeasedBackend::open(public_lock,effects),"non-private lock accepted");
    const auto nonempty_lock=owned/L"nonempty-lock";directory(nonempty_lock);directory(nonempty_lock/L"HagemiIME");
    protected_file(nonempty_lock/L"HagemiIME"/L"hagemi-install.lock","bad");
    check(!LeasedBackend::open(nonempty_lock,effects)&&read_text(nonempty_lock/L"HagemiIME"/L"hagemi-install.lock")=="bad","foreign lock mutated");
    fs::remove_all(owned);owned.clear();
    std::cout<<"actual protected provisioning, exclusive lease, persistent coordinator, recovery and ACL gates PASS\n";return 0;
  }catch(const std::exception& e){std::error_code ec;if(!owned.empty())fs::remove_all(owned,ec);std::cerr<<e.what()<<'\n';return 1;}
}
