#include "../src/installer_generation/windows_generation_cleanup.hpp"
#include <fstream>
#include <iterator>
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
  bool two_members;
  explicit FixtureImage(std::string bytes,bool second=false):data(std::move(bytes)),
    manifest("HAGEMI-GENERATION-1\n"+sha(data)+"\t"+std::to_string(data.size())+"\tbin/sample.bin\n"+
        (second?sha("second")+"\t6\tbin/second.bin\n":"")),
    digest(sha(manifest)),two_members(second){}
  void make(const fs::path& p)const{
    dir(p);dir(p/L"bin");file(p/L"bin"/L"sample.bin",data);
    if(two_members)file(p/L"bin"/L"second.bin","second");
    file(p/L"generation.manifest",manifest);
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
void terminal_cleanup(const fs::path& base,Operation operation,bool committed){
  const FixtureImage old("previous"),next("incoming");
  dir(base);const auto root=base/L"HagemiIME";dir(root);file(root/L"hagemi-install.lock","",true);
  auto lease=InstallLease::try_acquire(root);check(lease.has_value(),"cleanup lease");
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  auto r=initial(operation,old,next);write_record(store,std::nullopt,r);
  // Construct the valid durable terminal record with the existing transition
  // model; the corresponding final slot layout is created by this fixture.
  // No actual registration is performed in this test.
  if(committed){
    while(r.completed<step_count(operation)){
      const auto p=*intent(r,*expected(operation,r.completed));write_record(store,r,p);
      const auto d=*complete(p,*expected(operation,r.completed+1));write_record(store,p,d);r=d;
    }
  }else{
    auto back=*start_rollback(r,*expected(operation,0));write_record(store,r,back);r=back;
  }
  const auto terminal=*finish(r,*expected(operation,r.completed));write_record(store,r,terminal);
  const auto snapshot=*expected(operation,terminal.completed);
  const auto make_slot=[&](const fs::path& p,Image image){
    if(image==Image::previous)old.make(p);
    else if(image==Image::incoming)next.make(p);
    else check(image==Image::absent,"unexpected fixture slot image");
  };
  make_slot(root/L"active",snapshot.active);
  make_slot(root/L"parked",snapshot.parked);
  make_slot(root/L"staged",snapshot.staged);
  const auto observer=[&]()->std::optional<Image>{return snapshot.registration;};
  const auto read_bytes=[&](){
    std::ifstream in(root/L"journal.v1",std::ios::binary);check(bool(in),"read journal bytes");
    return std::string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
  };
  const auto bytes=read_bytes();check(bytes==*encode(terminal),"terminal journal bytes");
  const bool has_parked=snapshot.parked==Image::previous;
  const bool has_staged=snapshot.staged==Image::incoming;
  const auto cleanup=[&](){return cleanup_terminal_generation(*lease,terminal,terminal.previous_digest,terminal.incoming_digest,observer);};
  if(!has_parked&&!has_staged){
    check(cleanup()==CleanupOutcome::refused,"cleanup with no obsolete slot");
    check(read_bytes()==bytes,"done cleanup changed journal");
    if(snapshot.active==Image::absent)check(!fs::exists(root/L"active"),"unexpected active");
    else check(VerifiedGeneration::open(root/L"active",snapshot.active==Image::previous?old.digest:next.digest).has_value(),
               "already-clean active damaged");
    return;
  }
  const auto obsolete=root/(has_parked?L"parked":L"staged");
  const auto& obsolete_digest=has_parked?old.digest:next.digest;
  const auto verify_active=[&](){
    if(snapshot.active==Image::absent)check(!fs::exists(root/L"active"),"unexpected active");
    else check(VerifiedGeneration::open(root/L"active",snapshot.active==Image::previous?old.digest:next.digest).has_value(),
          "active generation damaged");
  };
  const auto verify_refusal=[&](){
    check(read_bytes()==bytes,"refusal mutated journal");
    check(VerifiedGeneration::open(obsolete,obsolete_digest).has_value(),"refusal damaged obsolete generation");
    verify_active();
  };
  auto foreign=terminal;foreign.nonce=std::string(32,'8');
  check(cleanup_terminal_generation(*lease,foreign,foreign.previous_digest,foreign.incoming_digest,observer)==CleanupOutcome::refused,
        "foreign journal cleanup");
  verify_refusal();
  check(cleanup_terminal_generation(*lease,terminal,"-",std::string(64,'e'),observer)==CleanupOutcome::refused,
        "wrong external digests");
  verify_refusal();
  check(cleanup_terminal_generation(*lease,terminal,terminal.previous_digest,terminal.incoming_digest,
      []()->std::optional<Image>{return std::nullopt;})==CleanupOutcome::refused,"unknown registration permitted cleanup");
  verify_refusal();
  // An extra file makes this generation foreign. Never delete its contents.
  file(obsolete/L"sentinel-extra.bin","keep-extra");
  check(cleanup()==CleanupOutcome::refused&&fs::exists(obsolete/L"sentinel-extra.bin"),"foreign inventory deletion");
  check(read_bytes()==bytes,"foreign inventory changed journal");
  {std::ifstream in(obsolete/L"sentinel-extra.bin",std::ios::binary);
   std::string value((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
   check(value=="keep-extra","foreign sentinel changed");}
  check(DeleteFileW((obsolete/L"sentinel-extra.bin").c_str())!=FALSE,"remove only owned fixture sentinel");
  verify_refusal();
  const auto sample=obsolete/L"bin"/L"sample.bin";
  const auto alternate=fs::path(sample.wstring()+L":fixture-extra");
  {
    Handle stream(CreateFileW(alternate.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    check(stream.valid(),"owned alternate stream");
    DWORD written=0;check(WriteFile(stream.value,"keep-stream",11,&written,nullptr)&&written==11,"alternate stream write");
  }
  check(cleanup()==CleanupOutcome::refused,"alternate stream permitted cleanup");
  {std::ifstream in(alternate,std::ios::binary);check(bool(in),"alternate stream missing");
   const std::string content((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
   check(content=="keep-stream","alternate stream modified");}
  check(read_bytes()==bytes,"alternate stream changed journal");
  check(DeleteFileW(alternate.c_str())!=FALSE,"remove only owned extra stream");
  verify_refusal();
  // A partial inventory, as could remain after an ambiguous deletion,
  // cannot authorize another cleanup. The surviving manifest stays exact.
  const auto manifest_path=obsolete/L"generation.manifest";
  const auto& image=has_parked?old:next;
  check(DeleteFileW(sample.c_str())!=FALSE,"create owned partial inventory");
  check(cleanup()==CleanupOutcome::refused&&!fs::exists(sample),"partial cleanup retried");
  {std::ifstream in(manifest_path,std::ios::binary);check(bool(in),"partial manifest removed");
   const std::string content((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
   check(content==image.manifest,"partial manifest modified");}
  check(read_bytes()==bytes,"partial cleanup changed journal");
  verify_active();file(sample,image.data);verify_refusal();
  {
    Handle blocked(CreateFileW((obsolete/L"bin"/L"sample.bin").c_str(),GENERIC_READ,FILE_SHARE_READ,
                   nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    check(blocked.valid(),"preflight blocker");
    check(cleanup()==CleanupOutcome::refused,"locked member accepted for cleanup");
    verify_refusal();
  }
  check(cleanup()==CleanupOutcome::cleaned,"verified terminal cleanup");
  check(!fs::exists(obsolete)&&read_bytes()==bytes,"cleanup result/journal");
  verify_active();
  check(cleanup()==CleanupOutcome::refused,"terminal cleanup replayed");
  check(read_bytes()==bytes,"cleanup replay changed journal");
  auto after=slot_detail::inspect_all(root,terminal);
  check(recover(terminal,after.snapshot(snapshot.registration))==Recovery::done,"terminal cleanup not recognized");
}
void terminal_cleanup_fault(const fs::path& base,unsigned mode){
  const FixtureImage old("previous",true),next("incoming",true);
  dir(base);const auto root=base/L"HagemiIME";dir(root);file(root/L"hagemi-install.lock","",true);
  auto lease=InstallLease::try_acquire(root);check(lease.has_value(),"fault cleanup lease");
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  auto r=initial(Operation::upgrade,old,next);write_record(store,std::nullopt,r);
  while(r.completed<step_count(r.operation)){
    const auto p=*intent(r,*expected(r.operation,r.completed));write_record(store,r,p);
    const auto d=*complete(p,*expected(r.operation,r.completed+1));write_record(store,p,d);r=d;
  }
  const auto terminal=*finish(r,*expected(r.operation,r.completed));write_record(store,r,terminal);
  const auto snapshot=*expected(terminal.operation,terminal.completed);
  check(snapshot.active==Image::incoming&&snapshot.parked==Image::previous&&snapshot.staged==Image::absent,
        "fault fixture layout");
  old.make(root/L"parked");next.make(root/L"active");
  const auto obsolete=root/L"parked";
  const auto read_file=[&](const fs::path& path){
    std::ifstream in(path,std::ios::binary);check(bool(in),"fault fixture file unreadable");
    return std::string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
  };
  const auto bytes=read_file(root/L"journal.v1");
  check(bytes==*encode(terminal),"fault fixture journal");
  const auto good=[&]()->std::optional<Image>{return snapshot.registration;};
  const auto preserved=[&](){
    check(read_file(root/L"journal.v1")==bytes,"fault changed journal bytes");
    auto state=store.read();
    check(state.record&&same_record(*state.record,terminal),"fault changed durable record");
    check(VerifiedGeneration::open(root/L"active",next.digest).has_value(),"fault changed active");
    check(!fs::exists(root/L"staged"),"fault changed staged");
  };
  check(VerifiedGeneration::open(obsolete,old.digest).has_value(),"fault obsolete precondition");
  if(mode==0){
    unsigned dispositions=0;bool first_removed=false,second_reached=false;
    // This injection fails the second dispatch, not the first actual
    // Win32 disposition; the implementation must retain partial state.
    const auto injected=[&](cleanup_detail::Item& item){
      ++dispositions;
      if(dispositions==2){
        second_reached=item.path==obsolete/L"bin"/L"second.bin";return false;
      }
      const bool removed=cleanup_detail::dispose(item);
      if(dispositions==1)first_removed=removed&&item.path==obsolete/L"bin"/L"sample.bin";
      return removed;
    };
    const auto result=cleanup_detail::cleanup_terminal_generation_impl(*lease,terminal,
        terminal.previous_digest,terminal.incoming_digest,good,injected);
    check(result==CleanupOutcome::ambiguous&&dispositions==2&&first_removed&&second_reached,
          "partial actual disposition not exercised");
    check(!fs::exists(obsolete/L"bin"/L"sample.bin")&&
          read_file(obsolete/L"bin"/L"second.bin")=="second"&&
          read_file(obsolete/L"generation.manifest")==old.manifest,"partial inventory not retained");
  }else{
    unsigned calls=0;bool post_reached=false,complete_delete=false,active_intact=false;
    const auto observer=[&]()->std::optional<Image>{
      if(++calls<4)return snapshot.registration;
      post_reached=true;
      complete_delete=!fs::exists(obsolete);
      active_intact=VerifiedGeneration::open(root/L"active",next.digest).has_value();
      if(mode==1)return std::nullopt;
      if(mode==2)return Image::foreign;
      throw std::runtime_error("fixture post-cleanup observation failed");
    };
    const auto result=cleanup_terminal_generation(*lease,terminal,
        terminal.previous_digest,terminal.incoming_digest,observer);
    check(result==CleanupOutcome::ambiguous&&calls==4&&post_reached&&complete_delete&&active_intact,
          "unconfirmed actual cleanup acknowledged or not exercised");
    check(!fs::exists(obsolete),"fault post-cleanup obsolete remains");
  }
  preserved();
  lease.reset();auto recovered=InstallLease::try_acquire(root);check(recovered.has_value(),"fault cleanup reacquire");
  WindowsRecordStore reopened(root,StoreSecurity::protected_product);
  const auto state=reopened.read();
  check(state.record&&same_record(*state.record,terminal),"fault cleanup durable record missing after reacquire");
  {
    const auto after=slot_detail::inspect_all(root,terminal);
    check(recover(terminal,after.snapshot(snapshot.registration))==(mode==0?Recovery::manual:Recovery::done),
          "fault cleanup recovery state");
  }
  check(cleanup_terminal_generation(*recovered,terminal,terminal.previous_digest,terminal.incoming_digest,good)==CleanupOutcome::refused,
        "fault cleanup blind replay");
  if(mode==0){
    check(!fs::exists(obsolete/L"bin"/L"sample.bin")&&
          read_file(obsolete/L"bin"/L"second.bin")=="second"&&
          read_file(obsolete/L"generation.manifest")==old.manifest,"partial replay modified survivors");
  }else check(!fs::exists(obsolete),"post cleanup replay re-created obsolete");
  preserved();
  std::cout<<"terminal cleanup fault mode "<<mode<<" actual disposition/recovery PASS\n";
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
    for(const auto op:{Operation::fresh,Operation::upgrade,Operation::remove})
      for(bool commit:{false,true})
        terminal_cleanup(owned/(L"cleanup-"+std::to_wstring(static_cast<unsigned>(op))+(commit?L"-commit":L"-revert")),op,commit);
    for(unsigned mode=0;mode<4;++mode)
      terminal_cleanup_fault(owned/(L"cleanup-fault-"+std::to_wstring(mode)),mode);
    fs::remove_all(owned);owned.clear();
    std::cout<<"actual lease-held generation move, reopen, reverse, durable intent, terminal cleanup and refusal PASS\n";return 0;
  }catch(const std::exception& e){std::error_code ec;if(!owned.empty())fs::remove_all(owned,ec);std::cerr<<e.what()<<'\n';return 1;}
}
