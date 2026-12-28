#include "../src/installer_session/windows_installer_session.hpp"
#include "../src/installer_session/registration_evidence.hpp"
#include "../src/installer_session/windows_generation_effects.hpp"
#include <type_traits>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>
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
  unsigned count=0,apply_calls=0,cleanup_calls=0,observe_calls=0,borrow_checks=0;
  fs::path expected_root;
  std::optional<hagemi::installer::Snapshot> registration_override;
  Image active_override=Image::absent;
  explicit FixtureEffects(Operation op):state(*expected(op,0)){}
  using Lease=hagemi::installer_root::InstallLease;
  void check_borrow(const Lease& lease){
    const auto* root=lease.held_root_path();
    check(root&&root->filename()==L"HagemiIME"&&*root==expected_root,"borrowed wrong product root");
    check(!Lease::try_acquire(*root),"borrowed lease did not hold exclusive operation lock");
    ++borrow_checks;
  }
  std::optional<Snapshot> observe(const Lease& lease,const Record&) override {
    check_borrow(lease);++observe_calls;
    if(registration_override){
      const auto image=hagemi::installer_session::registration_image(*registration_override,active_override);
      if(!image)return std::nullopt;
      auto mapped=state;mapped.registration=*image;return mapped;
    }
    return state;
  }
  void apply(const Lease& lease,const Record& r,Step s) override{
    check_borrow(lease);++apply_calls;
    check(pending_step(r)==s&&r.phase==Phase::intent,"effect not journaled");
    const auto action=recover(r,state);
    check(action==Recovery::execute_forward||action==Recovery::execute_reverse,"unexpected effect");
    state=*expected(r.operation,r.direction==Direction::forward?r.completed+1:r.completed-1);++count;
  }
  void cleanup(const Lease& lease,const Record& r) override{
    check_borrow(lease);++cleanup_calls;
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
using hagemi::installer_root::detail::Handle;
struct Child {
  Handle process;
  explicit Child(HANDLE h):process(h){}
  Child(const Child&)=delete;
  ~Child(){
    if(process.valid()&&WaitForSingleObject(process.value,0)==WAIT_TIMEOUT){
      TerminateProcess(process.value,99);WaitForSingleObject(process.value,5000);
    }
  }
};
std::unique_ptr<Child> launch(const fs::path& parent,const std::wstring& start,const std::wstring& release,const std::wstring& acquired,const std::wstring& ready){
  wchar_t exe[32768]{};
  const auto n=GetModuleFileNameW(nullptr,exe,32768);check(n>0&&n<32768,"child exe");
  std::wstring cmd=L"\""+std::wstring(exe,n)+L"\" --race \""+parent.wstring()+L"\" \""+start+L"\" \""+release+L"\" \""+acquired+L"\" \""+ready+L"\"";
  STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
  check(CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)!=FALSE,"create race child");
  Handle thread(pi.hThread);return std::make_unique<Child>(pi.hProcess);
}
int race_child(const fs::path& parent,const wchar_t* start,const wchar_t* release,const wchar_t* acquired,const wchar_t* ready){
  const auto scratch=parent.parent_path();
  if(parent.filename()!=L"race"||scratch.parent_path()!=fs::path(env(L"RUNNER_TEMP"))||
     scratch.filename().wstring().find(L"hagemi-session-")!=0)return 93;
  const auto open_event=[](DWORD access,const wchar_t* name){
    const auto raw=OpenEventW(access,FALSE,name);
    return Handle(raw?raw:INVALID_HANDLE_VALUE);
  };
  auto go=open_event(SYNCHRONIZE,start),done=open_event(SYNCHRONIZE,release),
       won=open_event(EVENT_MODIFY_STATE,acquired),is_ready=open_event(EVENT_MODIFY_STATE,ready);
  if(!go.valid()||!done.valid()||!won.valid()||!is_ready.valid()||
     !SetEvent(is_ready.value)||WaitForSingleObject(go.value,20000)!=WAIT_OBJECT_0)return 90;
  FixtureEffects effects(Operation::fresh);
  auto backend=LeasedBackend::open(parent,effects);
  if(!backend)return 11;
  if(!SetEvent(won.value))return 92;
  if(WaitForSingleObject(done.value,30000)!=WAIT_OBJECT_0)return 91;
  return 10;
}
BY_HANDLE_FILE_INFORMATION lock_identity(const fs::path& path){
  Handle h(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION info{};
  check(h.valid()&&GetFileInformationByHandle(h.value,&info)!=FALSE&&info.nNumberOfLinks==1&&
        info.nFileSizeLow==0&&info.nFileSizeHigh==0,"lock identity");return info;
}
void race_first_creation(const fs::path& parent){
  directory(parent);const auto root=parent/L"HagemiIME";
  const auto nonce=std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
  const auto start_name=L"Local\\HagemiSessionGo-"+nonce,release_name=L"Local\\HagemiSessionDone-"+nonce,acquired_name=L"Local\\HagemiSessionAcquired-"+nonce;
  const auto ready_a_name=L"Local\\HagemiSessionReadyA-"+nonce,ready_b_name=L"Local\\HagemiSessionReadyB-"+nonce;
  const auto new_event=[](const std::wstring& name){
    const auto raw=CreateEventW(nullptr,TRUE,FALSE,name.c_str());
    const auto error=GetLastError();
    Handle handle(raw?raw:INVALID_HANDLE_VALUE);
    check(handle.valid()&&error!=ERROR_ALREADY_EXISTS,"unique race event");
    return handle;
  };
  auto start=new_event(start_name),release=new_event(release_name),acquired=new_event(acquired_name),
       ready_a=new_event(ready_a_name),ready_b=new_event(ready_b_name);
  auto a=launch(parent,start_name,release_name,acquired_name,ready_a_name),
       b=launch(parent,start_name,release_name,acquired_name,ready_b_name);
  const HANDLE ready_events[]{ready_a.value,ready_b.value};
  check(WaitForMultipleObjects(2,ready_events,TRUE,20000)==WAIT_OBJECT_0,"both children not ready");
  check(SetEvent(start.value)!=FALSE,"start race");
  const HANDLE children[]{a->process.value,b->process.value};
  const auto first=WaitForMultipleObjects(2,children,FALSE,20000);
  check(first==WAIT_OBJECT_0||first==WAIT_OBJECT_0+1,"race loser did not return");
  const auto loser=first-WAIT_OBJECT_0,winner=1u-loser;
  DWORD code=99;
  check(GetExitCodeProcess(children[loser],&code)!=FALSE&&code==11,"expected one refused process");
  check(WaitForSingleObject(acquired.value,20000)==WAIT_OBJECT_0&&WaitForSingleObject(children[winner],0)==WAIT_TIMEOUT,"winning child did not hold lease");
  const auto old=lock_identity(root/L"hagemi-install.lock");
  check(SetEvent(release.value)!=FALSE,"release race winner");
  check(WaitForSingleObject(children[winner],15000)==WAIT_OBJECT_0&&GetExitCodeProcess(children[winner],&code)!=FALSE&&code==10,"winning child result");
  FixtureEffects effects(Operation::fresh);auto owner=LeasedBackend::open(parent,effects);
  check(bool(owner)&&owner->read().status==ReadStatus::absent,"race left residual journal or unusable lock");
  const auto current=lock_identity(root/L"hagemi-install.lock");
  check(old.dwVolumeSerialNumber==current.dwVolumeSerialNumber&&old.nFileIndexHigh==current.nFileIndexHigh&&old.nFileIndexLow==current.nFileIndexLow,"lock replaced across first race");
}
void change_owner_to_current_user(const fs::path& path){
  HANDLE token_raw=nullptr;check(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token_raw)!=FALSE,"query caller token");
  Handle token(token_raw);DWORD bytes=0;
  check(!GetTokenInformation(token.value,TokenUser,nullptr,0,&bytes)&&GetLastError()==ERROR_INSUFFICIENT_BUFFER&&bytes>0&&bytes<65536,"token size");
  std::vector<unsigned char> storage(bytes);
  check(GetTokenInformation(token.value,TokenUser,storage.data(),bytes,&bytes)!=FALSE,"token user");
  const auto* user=reinterpret_cast<const TOKEN_USER*>(storage.data());
  check(!hagemi::installer_root::detail::trusted_sid(user->User.Sid),"fixture caller is trusted group/system");
  std::wstring mutable_path=path.wstring();
  check(SetNamedSecurityInfoW(mutable_path.data(),SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION,
                              user->User.Sid,nullptr,nullptr,nullptr)==ERROR_SUCCESS,"fixture owner");
}
void transaction(const fs::path& parent,Operation op,bool reverse){
  directory(parent);FixtureEffects effects(op);
  auto backend=LeasedBackend::open(parent,effects);check(bool(backend),"provision and acquire");
  const auto root=parent/L"HagemiIME";
  effects.expected_root=root;
  check(fs::file_size(root/L"hagemi-install.lock")==0,"lock bytes");
  check(!LeasedBackend::open(parent,effects),"second lease acquired");
  check(begin(*backend,first(op))==TickResult::progressed,"begin durable");
  bool direct_refused=false;
  try{backend->apply(first(op),*step_at(op,0));}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.count==0&&effects.apply_calls==0,"direct effect without intent accepted");
  direct_refused=false;
  try{backend->cleanup(first(op));}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.cleanup_calls==0,"direct cleanup without terminal accepted");
  check(advance(*backend)==TickResult::progressed,"intent durable");
  const auto saved=backend->read();check(saved.record.has_value(),"accepted intent record");
  auto foreign=*saved.record;foreign.nonce=std::string(32,'9');
  const auto before_foreign=effects.observe_calls;
  check(!backend->observe(foreign)&&effects.observe_calls==before_foreign,"foreign nonce reached observer");
  direct_refused=false;
  try{backend->apply(foreign,*pending_step(foreign));}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.apply_calls==0,"foreign nonce reached effect");
  direct_refused=false;
  const auto wrong=*pending_step(*saved.record)==Step::unregister_previous?Step::publish_incoming:Step::unregister_previous;
  try{backend->apply(*saved.record,wrong);}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.apply_calls==0,"wrong step reached effect");
  check(advance(*backend)==TickResult::progressed,"fixture effect applied");
  direct_refused=false;
  try{backend->apply(*saved.record,*pending_step(*saved.record));}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.apply_calls==1,"already applied intent reached effect");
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
  const auto cleanup_calls=effects.cleanup_calls;
  direct_refused=false;
  try{backend->cleanup(*read.record);}catch(const std::runtime_error&){direct_refused=true;}
  check(direct_refused&&effects.cleanup_calls==cleanup_calls,"already clean terminal reached cleanup");
  check(advance(*backend)==TickResult::done&&effects.count==n,"terminal replay");
  check(effects.observe_calls>0&&effects.apply_calls>0&&
        effects.borrow_checks==effects.observe_calls+effects.apply_calls+effects.cleanup_calls,
        "callbacks did not use the session's held lease");
  const bool needs_cleanup=reverse?op!=Operation::remove:op!=Operation::fresh;
  check((effects.cleanup_calls>0)==needs_cleanup,"cleanup callback coverage");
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
void registration_evidence_blocks_coordinator(const fs::path& parent){
  using hagemi::installer::Ownership;
  using hagemi::installer::Profile;
  using Evidence=hagemi::installer::Snapshot;
  directory(parent);FixtureEffects effects(Operation::fresh);
  effects.expected_root=parent/L"HagemiIME";
  auto backend=LeasedBackend::open(parent,effects);check(bool(backend),"evidence fixture lease");
  const auto initial=first(Operation::fresh);
  struct Negative{Evidence evidence;Image active;};
  const Negative invalid[]={
    {{Ownership::owned,Ownership::absent,Profile::owned},Image::incoming},
    {{Ownership::absent,Ownership::absent,Profile::unknown},Image::absent},
    {{Ownership::owned,Ownership::owned,Profile::owned},Image::foreign}};
  for(const auto& sample:invalid){
    effects.registration_override=sample.evidence;effects.active_override=sample.active;
    check(begin(*backend,initial)==TickResult::blocked&&backend->read().status==ReadStatus::absent&&
          effects.apply_calls==0&&effects.cleanup_calls==0,"partial evidence created durable initial record");
  }
  effects.registration_override.reset();
  check(begin(*backend,initial)==TickResult::progressed&&advance(*backend)==TickResult::progressed,
        "valid evidence did not create durable intent");
  const auto saved=backend->read();
  check(saved.record&&saved.record->phase==Phase::intent,"expected pending intent");
  const auto journal=effects.expected_root/L"journal.v1";
  const auto original=read_text(journal);
  for(const auto& sample:invalid){
    effects.registration_override=sample.evidence;effects.active_override=sample.active;
    check(advance(*backend)==TickResult::blocked&&request_rollback(*backend)==TickResult::blocked,
          "partial evidence permitted effect or rollback");
    check(matches(backend->read(),*saved.record)&&read_text(journal)==original&&
          effects.apply_calls==0&&effects.cleanup_calls==0,"blocked evidence altered durable record or invoked effect");
  }
  effects.registration_override.reset();drive(*backend);
  const auto completed=backend->read();
  check(completed.record&&completed.record->phase==Phase::committed,
        "restored evidence did not complete");
}
void registration_evidence(){
  using hagemi::installer::Ownership;
  using hagemi::installer::Profile;
  using hagemi::installer_session::registration_image;
  using Evidence=hagemi::installer::Snapshot;
  constexpr Ownership ownership[]={Ownership::absent,Ownership::owned,Ownership::foreign,Ownership::unknown};
  constexpr Profile profiles[]={Profile::absent,Profile::owned,Profile::unknown};
  constexpr Image images[]={Image::absent,Image::previous,Image::incoming,Image::foreign};
  static_assert(!std::is_copy_constructible_v<hagemi::installer_root::InstallLease>);
  static_assert(!std::is_move_constructible_v<LeasedBackend>);
  unsigned tested=0;
  for(auto a:ownership)for(auto b:ownership)for(auto p:profiles)for(auto active:images){
    const auto observed=registration_image(Evidence{a,b,p},active);
    if(active==Image::foreign)check(!observed,"foreign generation accepted");
    else if(a==Ownership::absent&&b==Ownership::absent&&p==Profile::absent)
      check(observed==Image::absent,"exact absence misclassified");
    else if(a==Ownership::owned&&b==Ownership::owned&&p==Profile::owned&&
            (active==Image::previous||active==Image::incoming))
      check(observed==active,"verified owned generation misclassified");
    else check(!observed,"partial or unknown registration accepted");
    ++tested;
  }
  check(tested==192,"registration evidence matrix incomplete");
  std::cout<<"registration evidence matrix 192/192 PASS\n";
}
void elevation_gate(){
  using hagemi::installer_session::program_files_detail::elevated_admin_token;
  using hagemi::installer_session::program_files_detail::elevated_installer;
  check(!elevated_admin_token(INVALID_HANDLE_VALUE)&&!elevated_admin_token(nullptr),
        "invalid token accepted");
  HANDLE raw=nullptr;
  check(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,&raw)!=FALSE&&raw,
        "open test process token");
  Handle process(raw);
  check(elevated_admin_token(process.value)&&elevated_installer(),"hosted elevated admin refused");
  alignas(DWORD) std::array<BYTE,SECURITY_MAX_SID_SIZE> admin{};
  DWORD size=static_cast<DWORD>(admin.size());
  check(CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,admin.data(),&size)!=FALSE,
        "administrator SID fixture");
  SID_AND_ATTRIBUTES disable{admin.data(),0};
  HANDLE limited_raw=nullptr;
  check(CreateRestrictedToken(process.value,DISABLE_MAX_PRIVILEGE,1,&disable,0,nullptr,0,nullptr,
                              &limited_raw)!=FALSE&&limited_raw,"create restricted token fixture");
  Handle limited(limited_raw);
  check(!elevated_admin_token(limited.value),"admin-disabled restricted token accepted");
  check(ImpersonateSelf(SecurityImpersonation)!=FALSE,"impersonate test thread");
  const bool accepted=elevated_installer();
  const bool reverted=RevertToSelf()!=FALSE;
  check(reverted&&!accepted&&elevated_installer(),"impersonated thread accepted or failed to revert");
  std::cout<<"elevated admin and impersonation gate PASS (read-only token checks)\n";
}
void known_folder_parent(){
  using hagemi::installer_session::ProgramFilesParent;
  using hagemi::installer_session::program_files_detail::parent_descriptor;
  const auto accepts=[](const wchar_t* sddl){
    Descriptor d;check(d.initialize(sddl),"parent descriptor fixture");
    return parent_descriptor(d.memory.value);
  };
  check(accepts(L"O:S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464"
                L"D:(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)(A;OICIIO;FA;;;CO)"),
        "TrustedInstaller owner and inherit-only Creator Owner refused");
  check(!accepts(L"O:BUD:(A;;FA;;;SY)(A;;GRGX;;;BU)"),"untrusted parent owner");
  check(!accepts(L"O:BAD:(A;;FA;;;SY)(A;;FA;;;BU)"),"untrusted parent write allowed");
  check(!accepts(L"O:BAD:(A;;GR;;;BU)(A;;0x40;;;BU)"),"untrusted parent delete-child allowed");
  check(!accepts(L"O:BAD:(D;;FA;;;BU)(A;;FA;;;BU)"),"deny masked permissive parent allow");
  check(!accepts(L"O:BAD:(A;;FA;;;SY)(A;;FW;;;CO)"),"effective Creator Owner grant allowed");
  hagemi::installer_session::program_files_detail::ShellPath os;
  check(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64,0,nullptr,&os.value))&&os.value,
        "native x64 known-folder lookup failed");
  const fs::path expected_parent(os.value);
  const auto product=expected_parent/L"HagemiIME";
  const auto before=GetFileAttributesW(product.c_str());
  auto parent=ProgramFilesParent::open();
  check(parent.has_value()&&parent->path()==expected_parent,"actual Program Files parent proof refused");
  // The OS directory itself is only read. Never invoke the provisioning
  // entry point on Program Files in these tests.
  check(GetFileAttributesW(product.c_str())==before,"read-only parent proof changed product");
  std::cout<<"native x64 Program Files parent identity and effective ACL PASS (read-only)\n";
}

using hagemi::installer_session::GenerationEffects;
using hagemi::installer_session::RegistrationPort;
using hagemi::installer_generation::VerifiedGeneration;
std::string hash_bytes(std::string_view bytes){
  hagemi::installer_payload::Digest digest{};
  check(hagemi::installer_generation::win_detail::hash_manifest_bytes(bytes,digest),"fixture hash");
  constexpr char hex[]="0123456789abcdef";
  std::string out;
  for(auto byte:digest){out+=hex[byte>>4];out+=hex[byte&15];}
  return out;
}
struct PhysicalImage{
  std::string payload,manifest,digest;
  explicit PhysicalImage(std::string value):payload(std::move(value)),
    manifest("HAGEMI-GENERATION-1\n"+hash_bytes(payload)+"\t"+std::to_string(payload.size())+"\tbin/payload.bin\n"),
    digest(hash_bytes(manifest)){}
  void create(const fs::path& path)const{
    directory(path);directory(path/L"bin");
    protected_file(path/L"bin"/L"payload.bin",payload,true);
    protected_file(path/L"generation.manifest",manifest,true);
  }
};
struct RegistrationFixture final:RegistrationPort{
  using Ownership=hagemi::installer::Ownership;
  using Profile=hagemi::installer::Profile;
  using Evidence=hagemi::installer::Snapshot;
  using Request=hagemi::installer::Request;
  using Result=hagemi::installer::Result;
  fs::path root;
  bool registered=false,partial=false,fail_after_effect=false,partial_after_effect=false;
  unsigned calls=0,post_effect_observations=0;
  RegistrationFixture(const fs::path& expected,bool is_registered):root(expected),registered(is_registered){}
  Evidence inspect(const Lease& lease)override{
    check(lease.held_root_path()&&*lease.held_root_path()==root&&!Lease::try_acquire(root),
          "registration observer lacks actual lease");
    if(partial){
      if(partial_after_effect)++post_effect_observations;
      return {Ownership::owned,Ownership::absent,Profile::unknown};
    }
    return registered?Evidence{Ownership::owned,Ownership::owned,Profile::owned}:
                      Evidence{Ownership::absent,Ownership::absent,Profile::absent};
  }
  Result apply_pair(const Lease& lease,const Proof& proof,Request request)override{
    (void)inspect(lease);
    check(proof.manifest().files.size()==1,"registration did not borrow whole active proof");
    Handle writer(CreateFileW((root/L"active"/L"bin"/L"payload.bin").c_str(),GENERIC_WRITE,
        FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    check(!writer.valid(),"active proof did not prevent write at registration effect");
    check(!MoveFileExW((root/L"active").c_str(),(root/L"unexpected").c_str(),0),"active proof did not prevent rename");
    check(!partial&&registered==(request==Request::uninstall),"unexpected paired action");
    ++calls;registered=request==Request::install;
    if(partial_after_effect)partial=true;
    return fail_after_effect?Result::failed_not_restored:Result::applied;
  }
};
void physical_transaction(const fs::path& parent,Operation op,bool reverse){
  const PhysicalImage old("previous"),next("incoming");
  directory(parent);const auto root=parent/L"HagemiIME";
  RegistrationFixture port(root,op!=Operation::fresh);
  Record initial=first(op);
  initial.previous_digest=op==Operation::fresh?"-":old.digest;
  initial.incoming_digest=op==Operation::remove?"-":next.digest;
  GenerationEffects effects(initial.previous_digest,initial.incoming_digest,port);
  auto b=LeasedBackend::open(parent,effects);check(bool(b),"physical transaction lease");
  if(op!=Operation::fresh)old.create(root/L"active");
  if(op!=Operation::remove)next.create(root/L"staged");
  auto bad=initial;
  if(op==Operation::remove)bad.previous_digest=std::string(64,'a');
  else bad.incoming_digest=std::string(64,'a');
  check(begin(*b,bad)==TickResult::blocked&&b->read().status==ReadStatus::absent,"wrong trusted digest created record");
  // Disk, manifest and initial record are exactly matched. An independently
  // wrong trusted digest alone must block this transaction.
  b.reset();
  GenerationEffects wrong_trust(bad.previous_digest,bad.incoming_digest,port);
  b=LeasedBackend::open(parent,wrong_trust);check(bool(b),"wrong trust lease");
  check(begin(*b,initial)==TickResult::blocked&&b->read().status==ReadStatus::absent&&
        port.calls==0,"untrusted digest binding accepted matched physical generation");
  b.reset();b=LeasedBackend::open(parent,effects);check(bool(b),"correct trust lease");
  port.partial=true;
  check(begin(*b,initial)==TickResult::blocked&&b->read().status==ReadStatus::absent,"partial registration created record");
  port.partial=false;
  check(begin(*b,initial)==TickResult::progressed,"physical durable begin");
  // Advance all real effects, but interrupt before committing, so rollback
  // uses the same durable coordinator and reverses every completed effect.
  for(unsigned tick=0;tick<30;++tick){
    const auto current=b->read();
    check(current.record.has_value(),"physical journal missing");
    if(current.record->phase==Phase::ready&&current.record->completed==step_count(op))break;
    check(advance(*b)==TickResult::progressed,"physical forward advance");
    check(tick!=29,"physical forward did not converge");
  }
  const auto before=b->read();
  check(before.record&&before.record->phase==Phase::ready&&before.record->completed==step_count(op),"physical forward not complete");
  check(port.calls==(op==Operation::upgrade?2u:1u),"paired forward actions skipped");
  if(reverse){
    check(request_rollback(*b)==TickResult::progressed,"physical rollback intent");
    // Reacquire the same on-disk record and continue; no simulated journal.
    b.reset();b=LeasedBackend::open(parent,effects);check(bool(b),"physical rollback reacquire");
  }
  drive(*b);
  const auto terminal=b->read();
  check(terminal.record&&terminal.record->phase==(reverse?Phase::reverted:Phase::committed),"physical terminal record");
  const auto expected_active=reverse?initial.previous_digest:initial.incoming_digest;
  check(port.registered==(expected_active!="-"),"physical registration outcome");
  check(expected_active=="-"?!fs::exists(root/L"active"):bool(VerifiedGeneration::open(root/L"active",expected_active)),
        "physical active generation");
  check(!fs::exists(root/L"parked")&&!fs::exists(root/L"staged"),"physical terminal cleanup incomplete");
  const auto journal=read_text(root/L"journal.v1");
  const auto calls=port.calls;
  check(advance(*b)==TickResult::done&&port.calls==calls&&read_text(root/L"journal.v1")==journal,"physical terminal replay");
  check(calls==(op==Operation::upgrade?2u:1u)*(reverse?2u:1u),"paired reverse actions skipped");
}
void physical_ambiguous_registration(const fs::path& parent,bool success_with_partial_readback,bool direct=false){
  const PhysicalImage next("incoming");directory(parent);const auto root=parent/L"HagemiIME";
  RegistrationFixture port(root,false);
  auto initial=first(Operation::fresh);initial.incoming_digest=next.digest;
  GenerationEffects effects(initial.previous_digest,initial.incoming_digest,port);
  auto b=LeasedBackend::open(parent,effects);check(bool(b),"ambiguous transaction lease");
  next.create(root/L"staged");
  check(begin(*b,initial)==TickResult::progressed,"ambiguous begin");
  for(unsigned i=0;i<4;++i)check(advance(*b)==TickResult::progressed,"publish/registration intent");
  const auto pending=b->read();
  check(pending.record&&pending_step(*pending.record)==Step::register_incoming,"expected registration intent");
  const auto journal=read_text(root/L"journal.v1");
  port.fail_after_effect=!success_with_partial_readback;
  port.partial_after_effect=success_with_partial_readback;
  if(direct){
    check(success_with_partial_readback,"invalid direct test mode");
    bool refused=false;
    try{b->apply(*pending.record,Step::register_incoming);}catch(const std::runtime_error&){refused=true;}
    check(refused&&port.post_effect_observations>0,"adapter accepted applied result without confirmed post-observation");
  }else check(advance(*b)==TickResult::blocked,"ambiguous paired tick acknowledged");
  check(port.registered&&port.calls==1&&read_text(root/L"journal.v1")==journal,
        "ambiguous paired effect changed durable record");
  check(bool(VerifiedGeneration::open(root/L"active",next.digest)),"active proof lost");
  check(port.partial==success_with_partial_readback,"injected post-success observation not reached");
  port.fail_after_effect=false;port.partial_after_effect=false;port.partial=true;
  check(advance(*b)==TickResult::blocked&&request_rollback(*b)==TickResult::blocked&&port.calls==1&&
        read_text(root/L"journal.v1")==journal,"partial result authorized retry");
  b.reset();b=LeasedBackend::open(parent,effects);check(bool(b),"ambiguous reopen");
  port.partial=false;drive(*b);
  const auto final=b->read();
  check(port.calls==1&&final.record&&final.record->phase==Phase::committed,"ambiguous action replayed after evidence recovered");
}

int wmain(int argc,wchar_t** argv){
  fs::path owned;
  try{
    check(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows"&&env(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
          env(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted only");
    if(argc==7&&std::wstring_view(argv[1])==L"--race")return race_child(argv[2],argv[3],argv[4],argv[5],argv[6]);
    check(argc==1,"unexpected fixture arguments");
    registration_evidence();
    elevation_gate();
    known_folder_parent();
    const auto candidate=fs::path(env(L"RUNNER_TEMP"))/(L"hagemi-session-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    check(CreateDirectoryW(candidate.c_str(),nullptr)!=FALSE,"fixture ownership");owned=candidate;
    race_first_creation(owned/L"race");
    for(auto op:{Operation::fresh,Operation::upgrade,Operation::remove})
      for(bool reverse:{false,true})
        physical_transaction(owned/(L"physical-"+std::to_wstring(static_cast<unsigned>(op))+
          (reverse?L"-reverse":L"-commit")),op,reverse);
    physical_ambiguous_registration(owned/L"physical-ambiguous",false);
    physical_ambiguous_registration(owned/L"physical-success-partial",true);
    physical_ambiguous_registration(owned/L"physical-direct-post",true,true);
    std::cout<<"actual physical generation coordinator six cycles and ambiguous registration recovery PASS (paired registration synthetic)\n";
    registration_evidence_blocks_coordinator(owned/L"registration-evidence");
    transaction(owned/L"fresh",Operation::fresh,false);
    transaction(owned/L"upgrade",Operation::upgrade,true);
    transaction(owned/L"remove",Operation::remove,false);
    FixtureEffects effects(Operation::fresh);
    const auto missing_parent=owned/L"missing-parent";
    check(!LeasedBackend::open(missing_parent,effects)&&!fs::exists(missing_parent),"missing parent caused provisioning");
    const auto loose=owned/L"loose-parent";directory(loose,false);
    check(!LeasedBackend::open(loose,effects)&&!fs::exists(loose/L"HagemiIME"),"unprotected parent mutated");
    const auto existing=owned/L"existing";directory(existing);directory(existing/L"HagemiIME");
    protected_file(existing/L"HagemiIME"/L"sentinel","keep");
    check(!LeasedBackend::open(existing,effects)&&!fs::exists(existing/L"HagemiIME"/L"hagemi-install.lock"),"nonempty orphan provisioned");
    check(read_text(existing/L"HagemiIME"/L"sentinel")=="keep","orphan modified");
    const auto public_lock=owned/L"public-lock";directory(public_lock);directory(public_lock/L"HagemiIME");
    protected_file(public_lock/L"HagemiIME"/L"hagemi-install.lock","",true);
    check(!LeasedBackend::open(public_lock,effects),"non-private lock accepted");
    const auto ads_root=owned/L"ads-root";directory(ads_root);directory(ads_root/L"HagemiIME");
    const auto root_stream=fs::path((ads_root/L"HagemiIME").wstring()+L":extra");
    protected_file(root_stream,"keep");
    check(!LeasedBackend::open(ads_root,effects)&&!fs::exists(ads_root/L"HagemiIME"/L"hagemi-install.lock")&&read_text(root_stream)=="keep","root ADS accepted or changed");
    const auto ads_lock=owned/L"ads-lock";directory(ads_lock);directory(ads_lock/L"HagemiIME");
    const auto lock_path=ads_lock/L"HagemiIME"/L"hagemi-install.lock";
    protected_file(lock_path,"");const auto lock_stream=fs::path(lock_path.wstring()+L":extra");protected_file(lock_stream,"keep");
    check(!LeasedBackend::open(ads_lock,effects)&&read_text(lock_stream)=="keep"&&fs::file_size(lock_path)==0,"lock ADS accepted or changed");
    const auto linked=owned/L"linked";directory(linked);directory(linked/L"HagemiIME");
    const auto linked_lock=linked/L"HagemiIME"/L"hagemi-install.lock";
    protected_file(linked_lock,"");check(CreateHardLinkW((linked/L"outside.link").c_str(),linked_lock.c_str(),nullptr)!=FALSE,"external lock hardlink");
    check(!LeasedBackend::open(linked,effects),"hardlinked lock accepted");
    check(fs::remove(linked/L"outside.link")&&bool(LeasedBackend::open(linked,effects)),"restored lock refused");
    const auto wrong_owner=owned/L"wrong-owner";directory(wrong_owner);directory(wrong_owner/L"HagemiIME");
    const auto changed_lock=wrong_owner/L"HagemiIME"/L"hagemi-install.lock";protected_file(changed_lock,"");change_owner_to_current_user(changed_lock);
    check(!LeasedBackend::open(wrong_owner,effects),"untrusted lock owner accepted");
    const auto inherited=owned/L"inherited-lock";directory(inherited);
    Descriptor private_dir;check(private_dir.initialize(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"),"private directory ACL");
    check(CreateDirectoryW((inherited/L"HagemiIME").c_str(),&private_dir.attributes)!=FALSE,"private root");
    const auto inherited_lock=inherited/L"HagemiIME"/L"hagemi-install.lock";protected_file(inherited_lock,"");
    Descriptor unprotected;check(unprotected.initialize(L"O:BAD:(A;;FA;;;SY)(A;;FA;;;BA)"),"unprotected descriptor");
    check(SetFileSecurityW(inherited_lock.c_str(),DACL_SECURITY_INFORMATION|UNPROTECTED_DACL_SECURITY_INFORMATION,unprotected.memory.value)!=FALSE,"remove lock DACL protection");
    check(!LeasedBackend::open(inherited,effects),"unprotected lock accepted");
    const auto nonempty_lock=owned/L"nonempty-lock";directory(nonempty_lock);directory(nonempty_lock/L"HagemiIME");
    protected_file(nonempty_lock/L"HagemiIME"/L"hagemi-install.lock","bad");
    check(!LeasedBackend::open(nonempty_lock,effects)&&read_text(nonempty_lock/L"HagemiIME"/L"hagemi-install.lock")=="bad","foreign lock mutated");
    fs::remove_all(owned);owned.clear();
    std::cout<<"actual protected provisioning, exclusive lease, persistent coordinator, recovery and ACL gates PASS\n";return 0;
  }catch(const std::exception& e){std::error_code ec;if(!owned.empty())fs::remove_all(owned,ec);std::cerr<<e.what()<<'\n';return 1;}
}
