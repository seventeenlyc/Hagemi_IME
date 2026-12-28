#include "../src/installer_generation/windows_generation_slots.hpp"
#include <sddl.h>
#include <iostream>
#include <stdexcept>
namespace fs=std::filesystem;
using namespace hagemi::install_journal;
using namespace hagemi::installer_generation;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::Handle;
void check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
std::wstring env(const wchar_t* k){
  const auto n=GetEnvironmentVariableW(k,nullptr,0);check(n>1&&n<32768,"hosted env missing");
  std::wstring out(n,L'\0');const auto got=GetEnvironmentVariableW(k,out.data(),n);
  check(got&&got<n,"hosted env changed");out.resize(got);return out;
}
struct Descriptor{
  PSECURITY_DESCRIPTOR sd=nullptr;SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const wchar_t* s){
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(s,SDDL_REVISION_1,&sd,nullptr)!=FALSE,"SDDL");
    sa={static_cast<DWORD>(sizeof(sa)),sd,FALSE};
  }
  ~Descriptor(){if(sd)LocalFree(sd);}
  Descriptor(const Descriptor&)=delete;
};
void dir(const fs::path& path){
  Descriptor d(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)");
  check(CreateDirectoryW(path.c_str(),&d.sa)!=FALSE,"protected fixture dir");
}
void file(const fs::path& path,std::string_view bytes,bool private_file=false){
  Descriptor d(private_file?L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)":
                             L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)");
  Handle h(CreateFileW(path.c_str(),GENERIC_WRITE,0,&d.sa,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  check(h.valid(),"protected fixture file");
  if(!bytes.empty()){
    DWORD n=0;check(WriteFile(h.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&n==bytes.size(),"fixture write");
  }
}
std::string sha(std::string_view bytes){
  hagemi::installer_payload::Digest out{};
  check(win_detail::hash_manifest_bytes(bytes,out),"fixture hash");
  constexpr char digits[]="0123456789abcdef";
  std::string result;
  for(auto v:out){result+=digits[v>>4];result+=digits[v&15];}
  return result;
}
struct FixtureImage{
  std::string data,manifest,digest;
  explicit FixtureImage(std::string bytes):data(std::move(bytes)),
    manifest("HAGEMI-GENERATION-1\n"+sha(data)+"\t"+std::to_string(data.size())+"\tbin/sample.bin\n"),
    digest(sha(manifest)){}
  void make(const fs::path& p)const{
    dir(p);dir(p/L"bin");file(p/L"bin"/L"sample.bin",data);file(p/L"generation.manifest",manifest);
  }
};
std::optional<Image> registration_absent(){return Image::absent;}
Record initial(Operation op,const FixtureImage& old,const FixtureImage& next){
  return {op,Direction::forward,Phase::ready,0,std::string(32,'2'),
    op==Operation::fresh?"-":old.digest,op==Operation::remove?"-":next.digest};
}
void write_record(WindowsRecordStore& store,const std::optional<Record>& old,const Record& next){
  check(store.write(old,next)==WriteState::applied,"journal persistence");
}
void test_cycle(const fs::path& base,Operation operation,bool reverse){
  const FixtureImage old("previous"),next("incoming");dir(base);const auto root=base/L"HagemiIME";dir(root);
  file(root/L"hagemi-install.lock","",true);
  if(operation!=Operation::fresh)old.make(root/L"active");
  if(operation!=Operation::remove)next.make(root/L"staged");
  auto lease=InstallLease::try_acquire(root);check(lease.has_value(),"lease");
  auto live=std::move(*lease);check(!lease->held_root_path()&&live.held_root_path(),"moved lease");
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  auto r=initial(operation,old,next);
  const auto move=[&](const Record& state){
    return apply_generation_move(live,state,r.previous_digest,r.incoming_digest,registration_absent);
  };
  check(move(r)==MoveOutcome::refused,"absent journal accepted");
  write_record(store,std::nullopt,r);
  if(operation!=Operation::fresh){
    // The separate registration adapter is not yet implemented: model the
    // completed unregister using an exact durable journal transition.
    auto pending=*intent(r,*expected(operation,0));write_record(store,r,pending);
    auto completed=*complete(pending,*expected(operation,1));write_record(store,pending,completed);r=completed;
  }
  const auto moves=operation==Operation::upgrade?2u:1u;
  for(unsigned i=0;i<moves;++i){
    auto pending=*intent(r,*expected(operation,r.completed));write_record(store,r,pending);
    check(apply_generation_move(*lease,pending,r.previous_digest,r.incoming_digest,registration_absent)==MoveOutcome::refused,
          "moved-from lease allowed effect");
    check(apply_generation_move(live,pending,r.previous_digest,std::string(64,'f'),registration_absent)==MoveOutcome::refused,
          "untrusted expected digests accepted");
    check(apply_generation_move(live,pending,r.previous_digest,r.incoming_digest,
                                []()->std::optional<Image>{return Image::foreign;})==MoveOutcome::refused,
          "registration precondition ignored");
    check(move(pending)==MoveOutcome::moved,"actual forward move");
    check(move(pending)==MoveOutcome::refused,"durable intent replayed");
    auto completed=*complete(pending,*expected(operation,pending.completed+1));write_record(store,pending,completed);r=completed;
  }
  if(operation!=Operation::remove)check(VerifiedGeneration::open(root/L"active",next.digest).has_value(),"incoming not active");
  if(operation!=Operation::fresh)check(VerifiedGeneration::open(root/L"parked",old.digest).has_value(),"previous not parked");
  if(reverse){
    auto back=*start_rollback(r,*expected(operation,r.completed));write_record(store,r,back);r=back;
    for(unsigned i=0;i<moves;++i){
      auto pending=*intent(r,*expected(operation,r.completed));write_record(store,r,pending);
      check(move(pending)==MoveOutcome::moved,"actual reverse move");
      auto completed=*complete(pending,*expected(operation,pending.completed-1));write_record(store,pending,completed);r=completed;
    }
    if(operation!=Operation::fresh)check(VerifiedGeneration::open(root/L"active",old.digest).has_value(),"old not restored");
    if(operation!=Operation::remove)check(VerifiedGeneration::open(root/L"staged",next.digest).has_value(),"staged not restored");
  }
}
void blocked(const fs::path& base){
  const FixtureImage old("previous"),next("incoming");dir(base);const auto root=base/L"HagemiIME";dir(root);
  file(root/L"hagemi-install.lock","",true);next.make(root/L"staged");
  auto lease=InstallLease::try_acquire(root);check(lease.has_value(),"lease");
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  auto r=initial(Operation::fresh,old,next);write_record(store,std::nullopt,r);
  auto pending=*intent(r,*expected(r.operation,0));write_record(store,r,pending);
  const auto move=[&]{return apply_generation_move(*lease,pending,r.previous_digest,r.incoming_digest,registration_absent);};
  // A different but valid generation in the target slot must not be replaced.
  old.make(root/L"active");check(move()==MoveOutcome::refused,"occupied target overwritten");
  check(VerifiedGeneration::open(root/L"active",old.digest).has_value(),"foreign target modified");
  check(fs::remove_all(root/L"active")>0,"remove owned fixture");
  {
    auto guard=VerifiedGeneration::open(root/L"staged",next.digest);check(guard.has_value(),"held source");
    check(move()==MoveOutcome::ambiguous,"locked source effect claimed");
    check(!fs::exists(root/L"active")&&fs::exists(root/L"staged"),"locked source moved");
  }
  const auto sample=root/L"staged"/L"bin"/L"sample.bin";
  check(DeleteFileW(sample.c_str())!=FALSE,"remove owned sample");
  file(sample,"tampered");
  check(move()==MoveOutcome::refused&&!fs::exists(root/L"active"),"tampered generation moved");
  check(DeleteFileW(sample.c_str())!=FALSE,"remove tampered fixture");
  file(sample,next.data);
  auto foreign=pending;foreign.nonce=std::string(32,'3');
  check(apply_generation_move(*lease,foreign,r.previous_digest,r.incoming_digest,registration_absent)==MoveOutcome::refused,
        "foreign intent accepted");
  unsigned calls=0;
  const auto observer=[&]()->std::optional<Image>{
    ++calls;
    if(calls==2){
      Handle writer(CreateFileW((root/L"staged"/L"bin"/L"sample.bin").c_str(),GENERIC_WRITE,
                                 FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
      check(!writer.valid(),"source writable during final registration check");
      check(!MoveFileExW((root/L"staged").c_str(),(root/L"other").c_str(),0),
            "source directory movable during final registration check");
    }
    return Image::absent;
  };
  check(apply_generation_move(*lease,pending,r.previous_digest,r.incoming_digest,observer)==MoveOutcome::moved&&calls==3,
        "explicit recovery move after final guarded checks");
}
void unconfirmed_post_move(const fs::path& base,unsigned mode){
  const FixtureImage old("previous"),next("incoming");dir(base);
  const auto root=base/L"HagemiIME";dir(root);file(root/L"hagemi-install.lock","",true);
  next.make(root/L"staged");
  auto lease=InstallLease::try_acquire(root);check(lease.has_value(),"lease");
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  auto r=initial(Operation::fresh,old,next);write_record(store,std::nullopt,r);
  const auto pending=*intent(r,*expected(r.operation,0));write_record(store,r,pending);
  unsigned calls=0;
  bool post_inventory_ok=false,writer_denied=false,mode_reached=false;
  const auto observer=[&]()->std::optional<Image>{
    if(++calls<3)return Image::absent;
    // Record independent observations rather than throwing assertions in
    // a callback whose intended failure is translated to ambiguous.
    post_inventory_ok=!fs::exists(root/L"staged")&&
                      VerifiedGeneration::open(root/L"active",next.digest).has_value();
    Handle writer(CreateFileW((root/L"active"/L"bin"/L"sample.bin").c_str(),GENERIC_WRITE,
                             FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    writer_denied=!writer.valid();
    mode_reached=true;
    if(mode==0)return std::nullopt;
    if(mode==1)return Image::foreign;
    throw std::runtime_error("fixture observation failed");
  };
  const auto outcome=apply_generation_move(*lease,pending,r.previous_digest,r.incoming_digest,observer);
  check(outcome==MoveOutcome::ambiguous&&calls==3,"unconfirmed real move acknowledged");
  check(post_inventory_ok&&writer_denied&&mode_reached,"post-move observation or retained proof missing");
  check(!fs::exists(root/L"staged")&&VerifiedGeneration::open(root/L"active",next.digest),
        "ambiguous real move was not applied");
  auto state=store.read();
  check(state.record&&same_record(*state.record,pending),"ambiguous intent overwritten");
  lease.reset();
  auto recovered=InstallLease::try_acquire(root);check(recovered.has_value(),"reacquire after unconfirmed move");
  WindowsRecordStore reopened(root,StoreSecurity::protected_product);
  state=reopened.read();check(state.record&&same_record(*state.record,pending),"original intent lost");
  {
    auto observed=slot_detail::inspect_all(root,*state.record);
    check(recover(*state.record,observed.snapshot(Image::absent))==Recovery::record_completion,
          "post-move recovery failed to recognize completion");
  }
  check(apply_generation_move(*recovered,pending,r.previous_digest,r.incoming_digest,registration_absent)==MoveOutcome::refused,
        "post-move replay allowed");
  const auto completed=*complete(pending,*expected(pending.operation,1));
  write_record(reopened,pending,completed);
  check(VerifiedGeneration::open(root/L"active",next.digest).has_value()&&!fs::exists(root/L"staged"),
        "recovery mutated generation");
}
int main(){
  fs::path owned;
  try{
    check(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&
          env(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&env(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted only");
    const auto candidate=fs::path(env(L"RUNNER_TEMP"))/(L"hagemi-slots-"+std::to_wstring(GetCurrentProcessId())+
                        L"-"+std::to_wstring(GetTickCount64()));
    check(CreateDirectoryW(candidate.c_str(),nullptr)!=FALSE,"fixture ownership");owned=candidate;
    test_cycle(owned/L"fresh",Operation::fresh,true);
    test_cycle(owned/L"upgrade",Operation::upgrade,true);
    test_cycle(owned/L"remove",Operation::remove,true);
    blocked(owned/L"blocked");
    unconfirmed_post_move(owned/L"post-unknown",0);
    unconfirmed_post_move(owned/L"post-foreign",1);
    unconfirmed_post_move(owned/L"post-exception",2);
    fs::remove_all(owned);owned.clear();
    std::cout<<"actual lease-held generation move, reopen, reverse, durable intent and refusal PASS\n";return 0;
  }catch(const std::exception& e){std::error_code ec;if(!owned.empty())fs::remove_all(owned,ec);std::cerr<<e.what()<<'\n';return 1;}
}
