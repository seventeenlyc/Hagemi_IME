#include "../src/installer_session/windows_installer_session.hpp"
#include "../src/installer_session/registration_evidence.hpp"
#include "../src/installer_generation/windows_generation_slots.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace fs=std::filesystem;
using namespace hagemi::install_journal;
using namespace hagemi::installer_generation;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::Handle;
using hagemi::installer_session::Effects;
using hagemi::installer_session::LeasedBackend;
using hagemi::installer_session::detail::Descriptor;
using hagemi::installer_transaction::TickResult;
void check(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
std::wstring env(const wchar_t* key){
  const auto n=GetEnvironmentVariableW(key,nullptr,0);
  check(n>1&&n<32768,"missing hosted environment");
  std::wstring v(n,L'\0');const auto k=GetEnvironmentVariableW(key,v.data(),n);
  check(k>0&&k<n,"environment changed");v.resize(k);return v;
}
void directory(const fs::path& p){
  Descriptor d;check(d.initialize(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)"),"directory ACL");
  check(CreateDirectoryW(p.c_str(),&d.attributes)!=FALSE,"create isolated directory");
}
void file(const fs::path& p,std::string_view raw){
  Descriptor d;check(d.initialize(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)"),"file ACL");
  Handle h(CreateFileW(p.c_str(),GENERIC_WRITE,0,&d.attributes,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  DWORD n=0;check(h.valid()&&WriteFile(h.value,raw.data(),static_cast<DWORD>(raw.size()),&n,nullptr)&&n==raw.size(),"write isolated file");
}
std::string sha(std::string_view raw){
  hagemi::installer_payload::Digest digest{};
  check(win_detail::hash_manifest_bytes(raw,digest),"hash");
  constexpr char hex[]="0123456789abcdef";
  std::string out;
  for(auto b:digest){out+=hex[b>>4];out+=hex[b&15];}return out;
}
struct Generation{
  std::string bytes,manifest,digest;
  explicit Generation(std::string value):bytes(std::move(value)),
    manifest("HAGEMI-GENERATION-1\n"+sha(bytes)+"\t"+std::to_string(bytes.size())+"\tfile.bin\n"),digest(sha(manifest)){}
  void make(const fs::path& p)const{directory(p);file(p/L"file.bin",bytes);file(p/L"generation.manifest",manifest);}
};
std::string text_file(const fs::path& p){std::ifstream f(p,std::ios::binary);return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>{}};}
struct RealSlotObserver final:Effects{
  Record trusted;fs::path root;bool partial=false,second_unknown=false,second_changed=false;unsigned observations=0;
  RealSlotObserver(Record r,fs::path path):trusted(std::move(r)),root(std::move(path)){}
  std::optional<Snapshot> observe(const InstallLease& lease,const Record& r)override{
    check(lease.held_root_path()&&*lease.held_root_path()==root&&!InstallLease::try_acquire(root),"same held root lease");
    ++observations;
    if(second_unknown&&observations==2)return std::nullopt;
    if(r.previous_digest!=trusted.previous_digest||r.incoming_digest!=trusted.incoming_digest)return std::nullopt;
    const auto slots=slot_detail::inspect_all(root,r);
    using O=hagemi::installer::Ownership;using P=hagemi::installer::Profile;
    using E=hagemi::installer::Snapshot;
    E raw=partial?E{O::owned,O::absent,P::unknown}:
      (trusted.previous_digest=="-"?E{O::absent,O::absent,P::absent}:E{O::owned,O::owned,P::owned});
    const auto reg=hagemi::installer_session::registration_image(raw,slots.active.image);
    if(!reg||slots.parked.image==Image::foreign||slots.staged.image==Image::foreign)return std::nullopt;
    auto state=slots.snapshot(*reg);
    if(second_changed&&observations==2)state.registration=state.registration==Image::absent?Image::previous:Image::absent;
    return state;
  }
  void apply(const InstallLease&,const Record&,Step)override{throw std::runtime_error("rollover must never apply effects");}
  void cleanup(const InstallLease&,const Record&)override{throw std::runtime_error("rollover must never cleanup");}
};
void write(WindowsRecordStore& store,const std::optional<Record>& current,const Record& next){
  check(store.write(current,next)==WriteState::applied,"persist model fixture record");
}
Record make_terminal(WindowsRecordStore& store,Operation op,bool commit,const Generation& old,const Generation& next){
  Record r{op,Direction::forward,Phase::ready,0,std::string(32,'1'),
    op==Operation::fresh?"-":old.digest,op==Operation::remove?"-":next.digest};
  write(store,std::nullopt,r);
  if(commit){
    for(unsigned i=0;i<step_count(op);++i){
      auto pending=*intent(r,*expected(op,i));write(store,r,pending);
      auto completed=*complete(pending,*expected(op,i+1));write(store,pending,completed);r=completed;
    }
  }else{auto reverse=*start_rollback(r,*expected(op,0));write(store,r,reverse);r=reverse;}
  auto terminal=*finish(r,*expected(op,r.completed));write(store,r,terminal);return terminal;
}
void scenario(const fs::path& parent,Operation prior,bool commit,Operation next_op){
  const Generation old("old generation"),incoming("incoming generation"),next("next transaction");
  directory(parent);
  const auto root=parent/L"HagemiIME";
  const auto retained=commit?(prior==Operation::remove?"-":incoming.digest):
                              (prior==Operation::fresh?"-":old.digest);
  Record initial{next_op,Direction::forward,Phase::ready,0,std::string(32,'2'),retained,
                 next_op==Operation::remove?"-":next.digest};
  check(valid(initial),"fixture initial invalid");
  RealSlotObserver effects(initial,root);
  auto backend=LeasedBackend::open(parent,effects);check(bool(backend),"fixture session");
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  const Record terminal=make_terminal(store,prior,commit,old,incoming);
  if(retained==old.digest)old.make(root/L"active");
  else if(retained==incoming.digest)incoming.make(root/L"active");
  if(initial.incoming_digest!="-")next.make(root/L"staged");
  const auto journal=root/L"journal.v1";
  const auto original=text_file(journal);
  const auto blocked=[&](const Record& from,const Record& to){
    check(backend->rollover(from,to)==TickResult::blocked&&
          text_file(journal)==original&&hagemi::installer_transaction::matches(backend->read(),terminal),
          "refused rollover changed journal");
  };
  auto stale=terminal;stale.nonce=std::string(32,'7');blocked(stale,initial);
  auto reused=initial;reused.nonce=terminal.nonce;blocked(terminal,reused);
  auto bad=initial;
  if(bad.incoming_digest!="-")bad.incoming_digest=std::string(64,'a');
  else bad.previous_digest=std::string(64,'a');
  blocked(terminal,bad);
  // Keep the durable terminal, actual inventory and candidate record intact;
  // only the independently supplied trust pair changes.
  effects.observations=0;
  if(initial.incoming_digest!="-")effects.trusted.incoming_digest=std::string(64,'b');
  else effects.trusted.previous_digest=std::string(64,'b');
  blocked(terminal,initial);
  check(effects.observations==1,"independent digest mismatch did not reach observer");
  effects.trusted=initial;
  effects.partial=true;blocked(terminal,initial);effects.partial=false;
  old.make(root/L"parked");blocked(terminal,initial);
  check(fs::remove_all(root/L"parked")>0,"remove owned parked test image");
  if(retained!="-"){
    const auto p=root/L"active"/L"file.bin";
    check(DeleteFileW(p.c_str())!=FALSE,"tamper owned active");file(p,"wrong");
    blocked(terminal,initial);
    check(DeleteFileW(p.c_str())!=FALSE,"restore owned active");
    file(p,retained==old.digest?old.bytes:incoming.bytes);
  }
  effects.observations=0;effects.second_unknown=true;
  blocked(terminal,initial);check(effects.observations==2,"rollover did not re-observe evidence");
  effects.second_unknown=false;
  effects.observations=0;effects.second_changed=true;
  blocked(terminal,initial);check(effects.observations==2,"rollover accepted distinct second snapshot");
  effects.second_changed=false;
  check(backend->rollover(terminal,initial)==TickResult::progressed&&
        hagemi::installer_transaction::matches(backend->read(),initial),"actual rollover failed");
  const auto after=text_file(journal);
  check(after!=original&&backend->rollover(terminal,initial)==TickResult::blocked&&text_file(journal)==after,
        "terminal rollover replayed");
  if(retained!="-")check(VerifiedGeneration::open(root/L"active",retained).has_value(),"active mutated");
  if(initial.incoming_digest!="-")check(VerifiedGeneration::open(root/L"staged",initial.incoming_digest).has_value(),"staged mutated");
  check(!fs::exists(root/L"parked"),"parked recreated");
}
int main(){
  fs::path owned;
  try{
    check(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&env(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
          env(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted only");
    const auto p=fs::path(env(L"RUNNER_TEMP"))/(L"hagemi-rollover-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    check(CreateDirectoryW(p.c_str(),nullptr)!=FALSE,"fixture ownership");owned=p;
    scenario(owned/L"fresh-upgrade",Operation::fresh,true,Operation::upgrade);
    scenario(owned/L"reverted-remove",Operation::upgrade,false,Operation::remove);
    scenario(owned/L"removed-fresh",Operation::remove,true,Operation::fresh);
    scenario(owned/L"reverted-fresh",Operation::fresh,false,Operation::fresh);
    check(fs::remove_all(owned)>0,"fixture cleanup");owned.clear();
    std::cout<<"actual lease-bound terminal rollover four transitions, stable evidence, durable CAS, refusal and no replay PASS (synthetic registration)\n";
    return 0;
  }catch(const std::exception& e){if(!owned.empty()){std::error_code ec;fs::remove_all(owned,ec);}std::cerr<<e.what()<<'\n';return 1;}
}
