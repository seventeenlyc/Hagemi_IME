#include "../src/installer_generation/windows_generation_slots.hpp"
#include <sddl.h>
#include <array>
#include <algorithm>
#include <map>
#include <iostream>
#include <stdexcept>
#ifdef HAGEMI_REAL_PREVIEW_REGISTRATION
#include "../native/HagemiRegistrationBackend.hpp"
#include "../src/installer_session/registration_evidence.hpp"
#ifdef HAGEMI_NATIVE_PORT_FIXTURE
#include "../native/HagemiNativeRegistrationPort.hpp"
#include <thread>
#endif
#endif

namespace fs=std::filesystem;
using namespace hagemi::installer_generation;
using namespace hagemi::install_journal;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::Handle;
constexpr std::string_view kExpectedDigest="f817cea97354deefc1c8cd807838e8309626b7ad77ec2101b3044a9631196080";
void require(bool condition,const char* what){if(!condition)throw std::runtime_error(what);}
std::wstring environment(const wchar_t* name){
  const auto n=GetEnvironmentVariableW(name,nullptr,0);
  require(n>1&&n<32768,"missing hosted environment");
  std::wstring value(n,L'\0');
  const auto got=GetEnvironmentVariableW(name,value.data(),n);
  require(got&&got<n,"unstable environment");value.resize(got);return value;
}
struct Descriptor{
  PSECURITY_DESCRIPTOR sd=nullptr;SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const wchar_t* text){
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(text,SDDL_REVISION_1,&sd,nullptr)!=FALSE,"security descriptor");
    sa={static_cast<DWORD>(sizeof(sa)),sd,FALSE};
  }
  ~Descriptor(){if(sd)LocalFree(sd);}
  Descriptor(const Descriptor&)=delete;
};
void protected_dir(const fs::path& p){
  Descriptor security(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)");
  require(CreateDirectoryW(p.c_str(),&security.sa)!=FALSE,"protected fixture directory");
}
Handle new_file(const fs::path& p,bool lock=false){
  Descriptor security(lock?L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)":
                                L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GR;;;BU)");
  Handle h(CreateFileW(p.c_str(),GENERIC_WRITE,0,&security.sa,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  require(h.valid(),"create new protected fixture file");
  return h;
}
Handle source_handle(const fs::path& p,std::uint64_t& bytes){
  Handle h(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  BY_HANDLE_FILE_INFORMATION info{};LARGE_INTEGER len{};
  require(h.valid()&&GetFileType(h.value)==FILE_TYPE_DISK&&GetFileInformationByHandle(h.value,&info)&&
          !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&info.nNumberOfLinks==1&&
          hagemi::installer_root::detail::canonical_handle(h.value,p,false)&&GetFileSizeEx(h.value,&len)&&
          len.QuadPart>0&&static_cast<std::uint64_t>(len.QuadPart)<=kMaxGenerationBytes,
          "source file identity or size");
  bytes=static_cast<std::uint64_t>(len.QuadPart);return h;
}
void write_bytes(HANDLE h,const char* bytes,DWORD n){
  DWORD written=0;require(WriteFile(h,bytes,n,&written,nullptr)&&written==n,"protected copy write");
}
void require_eof(HANDLE h){
  char extra{};DWORD got=0;require(ReadFile(h,&extra,1,&got,nullptr)&&!got,"extra source bytes");
}
std::string read_bounded(HANDLE h,std::uint64_t n){
  require(n>0&&n<=kMaxManifestBytes,"read bound");
  std::string bytes(static_cast<size_t>(n),'\0');size_t offset=0;
  while(offset<bytes.size()){
    DWORD got=0;const auto want=static_cast<DWORD>(bytes.size()-offset);
    require(ReadFile(h,bytes.data()+offset,want,&got,nullptr)&&got&&got<=want,"bounded read");
    offset+=got;
  }
  require_eof(h);return bytes;
}
Handle held_source_dir(const fs::path& p){
  Handle h(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
  require(h.valid()&&hagemi::installer_root::detail::canonical_handle(h.value,p,true),"source directory identity");
  return h;
}
void copy_member(HANDLE in,const fs::path& target,std::uint64_t expected){
  LARGE_INTEGER len{},zero{};
  require(GetFileSizeEx(in,&len)&&len.QuadPart>0&&static_cast<std::uint64_t>(len.QuadPart)==expected&&
          SetFilePointerEx(in,zero,nullptr,FILE_BEGIN),"held source size mismatch");
  auto bytes=expected;
  auto out=new_file(target);
  std::array<char,65536> buffer{};
  while(bytes){
    const auto want=static_cast<DWORD>((std::min)(bytes,static_cast<std::uint64_t>(buffer.size())));
    DWORD got=0;require(ReadFile(in,buffer.data(),want,&got,nullptr)&&got&&got<=want,"source copy read");
    write_bytes(out.value,buffer.data(),got);bytes-=got;
  }
  require_eof(in);require(GetFileSizeEx(in,&len)&&len.QuadPart>0&&static_cast<std::uint64_t>(len.QuadPart)==expected,"held source size changed");require(FlushFileBuffers(out.value)!=FALSE,"protected copy flush");
}
std::string mirror_verified_stage(const fs::path& stage,const fs::path& destination,bool registration_layout=false){
  using namespace win_detail;
  const auto attrs=GetFileAttributesW(stage.c_str());
  require(attrs!=INVALID_FILE_ATTRIBUTES&&(attrs&FILE_ATTRIBUTE_DIRECTORY)&&!(attrs&FILE_ATTRIBUTE_REPARSE_POINT),
          "source staging directory");
  auto root_handle=held_source_dir(stage);
  std::uint64_t manifest_size=0;
  auto manifest_handle=source_handle(stage/native_path(kManifestName),manifest_size);
  const auto bytes=read_bounded(manifest_handle.value,manifest_size);
  hagemi::installer_payload::Digest digest{};
  require(hagemi::installer_payload::detail::parse(kExpectedDigest,digest),"fixed expected digest");
  const auto manifest=authenticated_manifest(bytes,digest);
  require(manifest&&manifest->files.size()==85,"source manifest count");
  // Hold every expected source directory and file before enumeration,
  // through the final re-enumeration. Never reopen a source by path to copy.
  std::vector<Handle> held_dirs;
  std::map<std::string,Handle> held_files;
  for(const auto& item:manifest->members)
    if(item.second.directory)held_dirs.push_back(held_source_dir(stage/native_path(item.second.path)));
  for(const auto& member:manifest->files){
    std::uint64_t actual=0;auto h=source_handle(stage/native_path(member.path),actual);
    require(actual==member.bytes,"held source member size");
    require(held_files.emplace(member.path,std::move(h)).second,"duplicate held source");
  }
  require(enumerate(stage,*manifest),"source inventory");
  // The source preview predates the installed registration DLL names.
  // Derive a new manifest solely from the authenticated original bytes;
  // do not let a renamed or self-reported inventory choose trusted digests.
  auto target=[](std::string_view path,bool rename){
    if(rename&&path=="x64/weaselx64.dll")return std::string("x64/HagemiIMEx64.dll");
    if(rename&&path=="x86/weasel.dll")return std::string("x86/HagemiIME.dll");
    return std::string(path);
  };
  std::string target_bytes=bytes;
  if(registration_layout){
    std::map<std::string,std::string> lines;
    unsigned renamed=0;
    for(const auto& member:manifest->files){
      const auto path=target(member.path,true);
      if(path!=member.path)++renamed;
      require(lines.emplace(fold(path),member.sha256+"\t"+std::to_string(member.bytes)+"\t"+path+"\n").second,
              "registration layout collision");
    }
    require(renamed==2,"registration layout did not rename both verified TSF DLLs");
    target_bytes=std::string(kHeader);
    for(const auto& line:lines)target_bytes+=line.second;
    const auto mapped=parse_manifest(target_bytes);
    require(mapped&&mapped->files.size()==85,"registration layout manifest");
  }
  hagemi::installer_payload::Digest target_digest{};
  require(hash_manifest_bytes(target_bytes,target_digest),"derived manifest SHA");
  std::string trusted;
  constexpr char hex[]="0123456789abcdef";
  for(auto byte:target_digest){trusted+=hex[byte>>4];trusted+=hex[byte&15];}
  require(registration_layout?trusted!=kExpectedDigest:trusted==kExpectedDigest,"manifest layout digest");
  protected_dir(destination);
  for(const auto& item:manifest->members)
    if(item.second.directory)protected_dir(destination/native_path(item.second.path));
  {
    auto h=new_file(destination/native_path(kManifestName));
    write_bytes(h.value,target_bytes.data(),static_cast<DWORD>(target_bytes.size()));
    require(FlushFileBuffers(h.value)!=FALSE,"manifest mirror flush");
  }
  for(const auto& member:manifest->files)
    copy_member(held_files.at(member.path).value,destination/native_path(target(member.path,registration_layout)),member.bytes);
  require(enumerate(stage,*manifest),"source inventory changed during mirror");
  const auto proof=VerifiedGeneration::open(destination,trusted);
  require(proof&&proof->manifest().files.size()==85,"derived native inventory proof");
  return trusted;
}
void checked_image(const fs::path& p){
  auto proof=VerifiedGeneration::open(p,kExpectedDigest);
  require(proof&&proof->manifest().files.size()==85,"complete native verified generation");
}
void absent_path(const fs::path& p){
  const auto attributes=GetFileAttributesW(p.c_str());
  require(attributes==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND,"expected absent slot");
}
void source_guard_probe(const fs::path& owned,const fs::path& junction){
  const auto probe=owned/L"source-probe";protected_dir(probe);protected_dir(probe/L"child");
  {auto h=new_file(probe/L"child"/L"sentinel.bin");write_bytes(h.value,"keep",4);}
  std::uint64_t n=0;auto root=held_source_dir(probe);auto child=held_source_dir(probe/L"child");
  auto sentinel=source_handle(probe/L"child"/L"sentinel.bin",n);
  require(n==4,"source probe bytes");
  require(!MoveFileExW((probe/L"child").c_str(),(probe/L"other").c_str(),0),"held source directory replaced");
  require(read_bounded(sentinel.value,n)=="keep","source guard sentinel changed");
  const auto junction_attrs=GetFileAttributesW(junction.c_str());
  require(junction_attrs!=INVALID_FILE_ATTRIBUTES&&(junction_attrs&FILE_ATTRIBUTE_DIRECTORY)&&
          (junction_attrs&FILE_ATTRIBUTE_REPARSE_POINT),"fixture junction missing or not a reparse directory");
  const auto target=junction.parent_path()/L"target";
  auto normal_target=held_source_dir(target);
  std::uint64_t outside_bytes=0;auto outside=source_handle(target/L"sentinel.txt",outside_bytes);
  require(outside_bytes>0,"junction target sentinel absent");
  bool junction_refused=false;
  try{auto unexpected=held_source_dir(junction);(void)unexpected;}
  catch(const std::exception&){junction_refused=true;}
  require(junction_refused,"source junction accepted");
}
void real_asset_negatives(const fs::path& staged){
  std::string selected;
  {
    auto proof=VerifiedGeneration::open(staged,kExpectedDigest);
    require(proof&&proof->manifest().files.size()==85,"negative probe baseline");
    selected=proof->manifest().files.front().path;
  }
  const auto path=staged/win_detail::native_path(selected);
  char saved=0;DWORD got=0;LARGE_INTEGER zero{};
  {
    Handle h(CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    require(h.valid()&&ReadFile(h.value,&saved,1,&got,nullptr)&&got==1&&
            SetFilePointerEx(h.value,zero,nullptr,FILE_BEGIN),"tamper owned fixture read");
    const char changed=static_cast<char>(static_cast<unsigned char>(saved)^1u);
    write_bytes(h.value,&changed,1);require(FlushFileBuffers(h.value)!=FALSE,"tamper flush");
  }
  require(!VerifiedGeneration::open(staged,kExpectedDigest),"tampered real payload accepted");
  {
    Handle h(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    require(h.valid(),"restore owned fixture");write_bytes(h.value,&saved,1);
    require(FlushFileBuffers(h.value)!=FALSE,"restore flush");
  }
  checked_image(staged);
  const auto unexpected=staged/L"unexpected-extra-file.bin";
  {auto h=new_file(unexpected);write_bytes(h.value,"extra",5);}
  require(!VerifiedGeneration::open(staged,kExpectedDigest),"unlisted extra file accepted");
  require(DeleteFileW(unexpected.c_str())!=FALSE,"remove only created test extra file");
  checked_image(staged);
}
std::string journal_bytes(const fs::path& root){
  std::uint64_t n=0;auto h=source_handle(root/L"journal.v1",n);require(n<=256,"journal size bound");
  return read_bounded(h.value,n);
}
void check_slots(const fs::path& root,bool active,bool staged){
  if(active)checked_image(root/L"active");else absent_path(root/L"active");
  if(staged)checked_image(root/L"staged");else absent_path(root/L"staged");
  absent_path(root/L"parked");
}
std::optional<Image> fixture_absent_registration(){return Image::absent;}
void persist(WindowsRecordStore& store,const std::optional<Record>& before,const Record& after){
  require(store.write(before,after)==WriteState::applied,"durable transition");
  auto current=store.read();require(current.record&&same_record(*current.record,after),"durable readback");
}
void run(const fs::path& root,const fs::path& stage){
  protected_dir(root);
  {auto lock=new_file(root/L"hagemi-install.lock",true);require(FlushFileBuffers(lock.value)!=FALSE,"lease file flush");}
  auto lease=InstallLease::try_acquire(root);require(lease.has_value(),"exclusive protected lease");
  mirror_verified_stage(stage,root/L"staged");
  checked_image(root/L"staged");
  require(!VerifiedGeneration::open(root/L"staged",std::string(64,'f')),"wrong independent digest accepted");
  real_asset_negatives(root/L"staged");
  // The real payload is never executed; the observer is explicitly synthetic.
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  Record initial{Operation::fresh,Direction::forward,Phase::ready,0,std::string(32,'9'),"-",std::string(kExpectedDigest)};
  persist(store,std::nullopt,initial);
  auto pending=intent(initial,*expected(initial.operation,0));require(pending.has_value(),"publish intent");
  persist(store,initial,*pending);
  const auto attempt=[&](const Record& record){
    return apply_generation_move(*lease,record,"-",kExpectedDigest,fixture_absent_registration);
  };
  const auto initial_intent_bytes=journal_bytes(root);
  require(apply_generation_move(*lease,*pending,"-",std::string(64,'f'),fixture_absent_registration)==MoveOutcome::refused,
          "wrong external digest authorized move");
  require(journal_bytes(root)==initial_intent_bytes,"wrong digest mutated journal");
  check_slots(root,false,true);
  require(attempt(*pending)==MoveOutcome::moved,"real preview publish");
  checked_image(root/L"active");absent_path(root/L"staged");
  require(attempt(*pending)==MoveOutcome::refused,"forward intent replay");
  require(journal_bytes(root)==initial_intent_bytes,"forward replay mutated journal");
  check_slots(root,true,false);
  auto forward_done=complete(*pending,*expected(initial.operation,1));require(forward_done.has_value(),"publish completion");
  persist(store,*pending,*forward_done);
  auto rollback=start_rollback(*forward_done,*expected(initial.operation,1));require(rollback.has_value(),"explicit rollback");
  persist(store,*forward_done,*rollback);
  auto reverse_intent=intent(*rollback,*expected(initial.operation,1));require(reverse_intent.has_value(),"rollback intent");
  persist(store,*rollback,*reverse_intent);
  const auto reverse_intent_bytes=journal_bytes(root);
  require(attempt(*reverse_intent)==MoveOutcome::moved,"real preview reverse publish");
  checked_image(root/L"staged");absent_path(root/L"active");
  require(attempt(*reverse_intent)==MoveOutcome::refused,"reverse intent replay");
  require(journal_bytes(root)==reverse_intent_bytes,"reverse replay mutated journal");
  check_slots(root,false,true);
  auto reverse_done=complete(*reverse_intent,*expected(initial.operation,0));require(reverse_done.has_value(),"rollback completion");
  persist(store,*reverse_intent,*reverse_done);
  auto terminal=finish(*reverse_done,*expected(initial.operation,0));require(terminal.has_value(),"rollback terminal");
  persist(store,*reverse_done,*terminal);
  // Retain staging until the isolated fixture is disposed; this is not a
  // production terminal cleanup implementation.
  checked_image(root/L"staged");
  std::cout<<"Actual preview 85/85 native verified; independent digest "<<kExpectedDigest
           <<"; real payload tamper/extra refusal, lease-held forward/reverse physical directory transition, durable readback and replay refusal PASS (synthetic registration)\n";
}

#ifdef HAGEMI_REAL_PREVIEW_REGISTRATION
namespace reg=hagemi::installer;
namespace native=hagemi::installer_registration_native;
void require_exact(const WindowsRecordStore& store,const Record& r){
  require(slot_detail::exact_journal(store,r),"exact durable registration intent");
}
void run_real_registration(const fs::path& root,const fs::path& stage){
  protected_dir(root);
  {auto lock=new_file(root/L"hagemi-install.lock",true);require(FlushFileBuffers(lock.value)!=FALSE,"flush lease");}
  auto lease=InstallLease::try_acquire(root);require(lease.has_value(),"actual registry fixture lease");
  native::RegistrationLock registry_lock;require(registry_lock.acquired,"exclusive native registration lock");
  const auto active=root/L"active";
  const auto digest=mirror_verified_stage(stage,root/L"staged",true);
  require(digest=="22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257",
          "deterministic fixed renamed manifest digest");
  native::WindowsRegistrationObserver observer(active);
  require(observer.inspect().absent(),"product already registered; refuse fixture");
  Record record{Operation::fresh,Direction::forward,Phase::ready,0,std::string(32,'7'),"-",digest};
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  const auto read_registration=[&]()->std::optional<Image>{
    const auto slot=slot_detail::inspect(active,record);
    return hagemi::installer_session::registration_image(observer.inspect(),slot.image);
  };
  const auto read_state=[&](){
    auto slots=slot_detail::inspect_all(root,record);
    auto registered=hagemi::installer_session::registration_image(observer.inspect(),slots.active.image);
    require(registered.has_value(),"unknown native registration evidence");
    return slots.snapshot(*registered);
  };
  const auto save_step=[&](const std::optional<Record>& next){
    require(next.has_value(),"invalid native fixture transition");
    persist(store,record,*next);record=*next;
  };
  persist(store,std::nullopt,record);
  save_step(intent(record,read_state()));
  require(apply_generation_move(*lease,record,"-",digest,read_registration)==MoveOutcome::moved,
          "actual registry fixture publish");
  save_step(complete(record,read_state()));
  save_step(intent(record,read_state()));
  require(pending_step(record)==Step::register_incoming,"register intent");
  {
    const auto proof=VerifiedGeneration::open(active,digest);
    require(proof&&proof->manifest().files.size()==85,"native active proof");
    require(!VerifiedGeneration::open(active,kExpectedDigest),"original renamed layout digest accepted");
    require_exact(store,record);
    require(!InstallLease::try_acquire(root),"actual fixture lease not exclusive");
    native::WindowsBackend backend(active);
    require(backend.inspect().absent(),"pre-registration must be absent");
    const auto original=journal_bytes(root);
    require(SetEnvironmentVariableW(L"HAGEMI_REG_FIXTURE_FAIL_X86",L"1")!=FALSE,"controlled failure flag");
    const auto failed=reg::transact(backend,reg::Request::install);
    require(SetEnvironmentVariableW(L"HAGEMI_REG_FIXTURE_FAIL_X86",L"0")!=FALSE,"clear controlled flag");
    require(failed==reg::Result::failed_restored&&backend.fixture_failure_hits()==1&&
            observer.inspect().absent()&&journal_bytes(root)==original,
            "native second architecture failure not restored");
    require_exact(store,record);
    require(reg::transact(backend,reg::Request::install)==reg::Result::applied,
            "native registration failed");
    require(observer.inspect().registered()&&backend.fixture_failure_hits()==1&&journal_bytes(root)==original,
            "native registered evidence or journal mismatch");
    require(!MoveFileExW(active.c_str(),(root/L"unexpected").c_str(),0),"active registration proof did not hold directory");
  }
  save_step(complete(record,read_state()));
  // Explicit rollback after genuine paired registration, before commit.
  save_step(start_rollback(record,read_state()));
  save_step(intent(record,read_state()));
  require(pending_step(record)==Step::register_incoming,"reverse register intent");
  {
    const auto proof=VerifiedGeneration::open(active,digest);
    require(proof&&proof->manifest().files.size()==85,"native active rollback proof");
    require_exact(store,record);
    native::WindowsBackend backend(active);
    require(backend.inspect().registered(),"pre-unregistration ownership");
    const auto original=journal_bytes(root);
    require(reg::transact(backend,reg::Request::uninstall)==reg::Result::applied&&
            observer.inspect().absent()&&journal_bytes(root)==original,"native paired unregister");
  }
  save_step(complete(record,read_state()));
  save_step(intent(record,read_state()));
  require(apply_generation_move(*lease,record,"-",digest,read_registration)==MoveOutcome::moved,
          "actual native reverse physical publish");
  save_step(complete(record,read_state()));
  save_step(finish(record,read_state()));
  require(record.phase==Phase::reverted&&observer.inspect().absent(),"native rollback terminal");
  absent_path(active);
  require(VerifiedGeneration::open(root/L"staged",digest).has_value(),"native rollback staged proof");
  // Preserve staged inventory and journal as evidence until runner disposal.
  std::cout<<"Actual 85/85 renamed preview generation "<<digest
           <<"; same lease, paired x64/x86 registry, controlled failure restored, explicit rollback, final registry absent PASS\n";
}

#ifdef HAGEMI_NATIVE_PORT_FIXTURE
namespace txn=hagemi::installer_transaction;
namespace session=hagemi::installer_session;
constexpr std::string_view kRenamedDigest="22834b3bd530bb6993f617a6052b96904f1b7d0e56056af12b82f81e0ef31257";
void run_native_port_boundaries(const fs::path& parent,const fs::path& stage){
  protected_dir(parent);
  const auto root=parent/L"HagemiIME";
  protected_dir(root);
  {auto lock=new_file(root/L"hagemi-install.lock",true);require(FlushFileBuffers(lock.value)!=FALSE,"flush boundary lease");}
  auto lease=InstallLease::try_acquire(root);require(lease.has_value(),"boundary lease");
  const auto active=root/L"active";
  const auto staged=root/L"staged";
  require(mirror_verified_stage(stage,active,true)==kRenamedDigest&&
          mirror_verified_stage(stage,staged,true)==kRenamedDigest,"real boundary fixture bytes");
  native::WindowsRegistrationObserver observer(active);
  require(observer.inspect().absent(),"boundary product must be absent");
  {
    native::NativeRegistrationPort port("-",std::string(kRenamedDigest));
    require(port.ready()&&port.inspect(*lease).absent(),"bound port ready");
    native::NativeRegistrationPort recursive("-",std::string(kRenamedDigest));
    require(!recursive.ready()&&recursive.inspect(*lease).profile==reg::Profile::unknown,
            "same-thread native mutex recursion accepted");
    auto wrong=VerifiedGeneration::open(staged,kRenamedDigest);
    auto proof=VerifiedGeneration::open(active,kRenamedDigest);
    require(wrong&&proof&&proof->held_root_path()&&*proof->held_root_path()==active,"actual active path proof");
    bool competing_ready=true,foreign_rejected=false;
    std::thread competing([&]{
      native::NativeRegistrationPort other("-",std::string(kRenamedDigest));
      competing_ready=other.ready();
      foreign_rejected=!port.ready()&&port.inspect(*lease).profile==reg::Profile::unknown&&
          port.apply_pair(*lease,*proof,reg::Request::install)==reg::Result::refused;
    });
    competing.join();require(!competing_ready&&foreign_rejected,"native registration thread gate failed");
    require(port.apply_pair(*lease,*wrong,reg::Request::install)==reg::Result::refused,"staged proof registered active");
    auto moved=std::move(*proof);
    require(!proof->held_root_path()&&!proof->held_manifest_digest()&&
            port.apply_pair(*lease,*proof,reg::Request::install)==reg::Result::refused,"moved-from active proof accepted");
    require(moved.held_root_path()&&*moved.held_root_path()==active,"proof move lost held identity");
    auto held_lease=std::move(*lease);
    require(!lease->held_root_path()&&port.inspect(*lease).profile==reg::Profile::unknown&&
            port.apply_pair(*lease,moved,reg::Request::install)==reg::Result::refused,"moved-from lease accepted");
    lease.reset();
    require(observer.inspect().absent()&&port.fixture_failure_hits()==0,"boundary rejects caused registration");
  }
  auto again=InstallLease::try_acquire(root);require(again.has_value(),"boundary lease released");
  {
    native::NativeRegistrationPort wrong_digest("-",std::string(64,'f'));
    auto proof=VerifiedGeneration::open(active,kRenamedDigest);
    require(wrong_digest.ready()&&proof&&
            wrong_digest.apply_pair(*again,*proof,reg::Request::install)==reg::Result::refused&&
            observer.inspect().absent(),"actual valid but independently untrusted active proof accepted");
  }
  std::cout<<"Native port wrong slot/digest, moved-from proof/lease, recursive/cross-thread mutex and foreign-thread call refusal PASS\n";
}
void run_coordinated_native(const fs::path& parent,const fs::path& stage,bool fail,bool poison=false){
  protected_dir(parent);
  const auto root=parent/L"HagemiIME";
  native::NativeRegistrationPort port("-",std::string(kRenamedDigest));
  require(port.ready(),"native port registration gate");
  if(poison)port.fixture_report_uncertain_after_restoration();
  session::GenerationEffects effects("-",std::string(kRenamedDigest),port);
  auto backend=session::LeasedBackend::open(parent,effects);
  require(bool(backend)&&!InstallLease::try_acquire(root),"single actual coordinator lease");
  require(mirror_verified_stage(stage,root/L"staged",true)==kRenamedDigest,"actual coordinator staged digest");
  native::WindowsRegistrationObserver observer(root/L"active");
  require(observer.inspect().absent(),"coordinator preflight registration absent");
  const Record initial{Operation::fresh,Direction::forward,Phase::ready,0,
      std::string(32,fail?'4':'3'),"-",std::string(kRenamedDigest)};
  require(txn::begin(*backend,initial)==txn::TickResult::progressed,"coordinator begin");
  for(unsigned tick=0;tick<10;++tick){
    const auto state=backend->read();
    require(state.record.has_value(),"actual coordinator durable record");
    if(state.record->phase==Phase::intent&&pending_step(*state.record)==Step::register_incoming)break;
    require(txn::advance(*backend)==txn::TickResult::progressed,"actual publish/intent transition");
    require(tick!=9,"did not reach register intent");
  }
  const auto pending=backend->read();
  require(pending.record&&pending_step(*pending.record)==Step::register_incoming,"expected persisted registry intent");
  const auto before=journal_bytes(root);
  if(fail){
    require(SetEnvironmentVariableW(L"HAGEMI_REG_FIXTURE_FAIL_X86",L"1")!=FALSE,"controlled x86 fixture fault");
    auto result=txn::advance(*backend);
    require(SetEnvironmentVariableW(L"HAGEMI_REG_FIXTURE_FAIL_X86",L"0")!=FALSE,"reset fixture switch");
    require(result==txn::TickResult::blocked&&port.fixture_failure_hits()==1&&observer.inspect().absent()&&
            journal_bytes(root)==before,"failed paired effect was not restored or was acknowledged");
  }else{
    require(txn::advance(*backend)==txn::TickResult::progressed&&observer.inspect().registered()&&
            journal_bytes(root)==before&&port.fixture_failure_hits()==0,"real coordinator paired operation");
    require(txn::advance(*backend)==txn::TickResult::progressed,"persist actual registration completion");
  }
  if(poison){
    require(!port.ready()&&!backend->observe(*pending.record)&&
            txn::advance(*backend)==txn::TickResult::blocked&&
            txn::request_rollback(*backend)==txn::TickResult::blocked&&
            port.fixture_failure_hits()==1&&journal_bytes(root)==before&&observer.inspect().absent(),
            "uncertain result not permanently poisoned or was replayed");
    require(VerifiedGeneration::open(root/L"active",kRenamedDigest).has_value(),"poisoned fixture active bytes changed");
    std::cout<<"Real coordinator simulated uncertain result after actual compensation; poisoned port, no observation/replay or journal mutation PASS\n";
    // The fixture deliberately simulates uncertainty only after the real
    // registry is restored; retain the pending journal until fixture disposal.
    return;
  }
  require(port.ready(),"confirmed result improperly poisoned");
  require(txn::request_rollback(*backend)==txn::TickResult::progressed,"explicit real coordinator rollback");
  bool finished=false;
  for(unsigned tick=0;tick<30;++tick){
    auto result=txn::advance(*backend);
    if(result==txn::TickResult::done){finished=true;break;}
    require(result==txn::TickResult::progressed,"actual rollback transaction blocked");
  }
  const auto terminal=backend->read();
  require(finished&&terminal.record&&terminal.record->phase==Phase::reverted&&observer.inspect().absent(),
          "actual rollback terminal or registry evidence missing");
  absent_path(root/L"active");absent_path(root/L"staged");absent_path(root/L"parked");
  const auto terminal_bytes=journal_bytes(root);
  require(txn::advance(*backend)==txn::TickResult::done&&journal_bytes(root)==terminal_bytes&&observer.inspect().absent(),
          "actual terminal replay");
  std::cout<<(fail?"Real coordinator x86 failure compensation":"Real coordinator successful 85/85 registry pair")
           <<"; explicit reverse move, terminal cleanup, durable replay refusal and final absence PASS\n";
}

#ifdef HAGEMI_INCOMING_IMPORT_FIXTURE
void drive_terminal(txn::Backend& backend){
  for(unsigned i=0;i<50;++i){
    auto result=txn::advance(backend);
    if(result==txn::TickResult::done)return;
    require(result==txn::TickResult::progressed,"real committed lifecycle did not progress");
  }
  require(false,"real lifecycle did not converge");
}
struct StageFaultEffects final:session::Effects{
  enum class Fault { none,journal_drift,pre_import_observation,post_publish_observation };
  session::GenerationEffects& delegate;
  Fault fault;unsigned observes=0;
  bool drift_written=false,pre_valid=false,pre_injected=false,post_valid=false,post_injected=false;
  StageFaultEffects(session::GenerationEffects& a,Fault f):delegate(a),fault(f){}
  std::optional<hagemi::install_journal::Snapshot> observe(const InstallLease& lease,const Record& r)override {
    auto value=delegate.observe(lease,r);
    ++observes;
    if(fault==Fault::journal_drift&&observes==2){
      require(value.has_value()&&lease.held_root_path(),"fixture drift requires actual observation and lease");
      WindowsRecordStore store(*lease.held_root_path(),StoreSecurity::protected_product);
      drift_written=store.write(std::nullopt,r)==WriteState::applied;
      require(drift_written,"fixture journal drift write");
    }
    if(fault==Fault::pre_import_observation&&observes==3){
      pre_valid=value.has_value()&&value->active==Image::absent&&value->registration==Image::absent&&
          value->parked==Image::absent&&value->staged==Image::absent;
      if(pre_valid){pre_injected=true;return std::nullopt;}
    }
    if(fault==Fault::post_publish_observation&&observes==4){
      post_valid=value.has_value()&&recover(r,*value)==Recovery::persist_intent;
      if(post_valid){post_injected=true;return std::nullopt;}
    }
    return value;
  }
  void apply(const InstallLease& lease,const Record& r,Step step)override {delegate.apply(lease,r,step);}
  void cleanup(const InstallLease& lease,const Record& r)override {delegate.cleanup(lease,r);}
};
void run_import_fault(const fs::path& parent,const fs::path& stage,StageFaultEffects::Fault fault){
  protected_dir(parent);
  const auto root=parent/L"HagemiIME",source=parent/L"immutable-source";
  require(mirror_verified_stage(stage,source,true)==kRenamedDigest,"fault fixture authentic source");
  auto proof=VerifiedGeneration::open(source,kRenamedDigest);
  require(proof.has_value(),"fault source proof");
  native::NativeRegistrationPort port("-",std::string(kRenamedDigest));
  session::GenerationEffects real("-",std::string(kRenamedDigest),port);
  StageFaultEffects effects(real,fault);
  auto backend=session::LeasedBackend::open(parent,effects);
  native::WindowsRegistrationObserver observer(root/L"active");
  require(port.ready()&&backend&&observer.inspect().absent(),"fault fixture initial absence");
  const Record initial{Operation::fresh,Direction::forward,Phase::ready,0,
      std::string(32,'2'),"-",std::string(kRenamedDigest)};
  namespace imp=hagemi::installer_generation::import_detail;
  const auto hits=imp::fixture_copy_failure_hits;
  if(fault==StageFaultEffects::Fault::none)imp::fixture_fail_after_first_copy=true;
  const bool staged=backend->stage_incoming(initial,*proof);
  imp::fixture_fail_after_first_copy=false;
  require(!staged&&observer.inspect().absent(),"fault falsely acknowledged or registry changed");
  const auto scratch=root/L".incoming-copy",published=root/L"staged";
  if(fault==StageFaultEffects::Fault::journal_drift){
    require(effects.observes==2&&effects.drift_written&&txn::matches(backend->read(),initial)&&
            imp::fixture_copy_failure_hits==hits,"journal drift fixture did not reach second observation");
    absent_path(scratch);absent_path(published);
  }else if(fault==StageFaultEffects::Fault::pre_import_observation){
    require(effects.observes==3&&effects.pre_valid&&effects.pre_injected&&
            backend->read().status==txn::ReadStatus::absent&&imp::fixture_copy_failure_hits==hits,
            "post-invalidation observation failure did not block import");
    absent_path(scratch);absent_path(published);
  }else if(fault==StageFaultEffects::Fault::post_publish_observation){
    require(effects.observes==4&&effects.post_valid&&effects.post_injected&&backend->read().status==txn::ReadStatus::absent&&
            VerifiedGeneration::open(published,kRenamedDigest).has_value(),"published evidence lost");
    absent_path(scratch);
    require(!backend->stage_incoming(initial,*proof)&&backend->read().status==txn::ReadStatus::absent&&
            VerifiedGeneration::open(published,kRenamedDigest).has_value(),"published evidence overwritten after failure");
  }else{
    require(imp::fixture_copy_failure_hits==hits+1&&backend->read().status==txn::ReadStatus::absent,
            "mid-copy failure did not occur after the first write");
    absent_path(published);
    auto scratch_guard=hagemi::installer_root::ProtectedRoot::open(scratch);
    const auto& first=proof->manifest().files.front();
    require(scratch_guard&&hagemi::installer_payload::verify_payload(*scratch_guard,
        win_detail::native_path(first.path),first.bytes,first.sha256),"first copied file did not survive failure");
    require(!backend->stage_incoming(initial,*proof)&&backend->read().status==txn::ReadStatus::absent&&
            observer.inspect().absent(),"partial copy replay or mutation");
    require(!VerifiedGeneration::open(scratch,kRenamedDigest),"partial copy unexpectedly complete");
  }
  std::cout<<"Real incoming import fault retained evidence and blocked replay: "<<static_cast<int>(fault)<<" PASS\n";
}
void run_import_lifecycle(const fs::path& parent,const fs::path& stage){
  protected_dir(parent);
  const auto root=parent/L"HagemiIME";
  const auto source=root.parent_path()/L"immutable-preview-source";
  const auto coexist=root.parent_path()/L"original-weasel-sentinel";
  protected_dir(coexist);
  {auto marker=new_file(coexist/L"keep.txt");write_bytes(marker.value,"keep",4);}
  require(mirror_verified_stage(stage,source,true)==kRenamedDigest,"trusted external source");
  auto proof=VerifiedGeneration::open(source,kRenamedDigest);
  require(proof.has_value(),"held external source proof");
  native::WindowsRegistrationObserver observer(root/L"active");
  require(observer.inspect().absent(),"fresh lifecycle registry must be absent");
  Record terminal{};
  {
    native::NativeRegistrationPort port("-",std::string(kRenamedDigest));
    session::GenerationEffects effects("-",std::string(kRenamedDigest),port);
    auto backend=session::LeasedBackend::open(parent,effects);
    require(port.ready()&&backend&&!InstallLease::try_acquire(root),"fresh lifecycle single lease");
    Record initial{Operation::fresh,Direction::forward,Phase::ready,0,
        std::string(32,'5'),"-",std::string(kRenamedDigest)};
    auto wrong=initial;wrong.incoming_digest=std::string(64,'e');
    require(!backend->stage_incoming(wrong,*proof)&&backend->read().status==txn::ReadStatus::absent,
            "wrong incoming digest created state");
    absent_path(root/L"staged");absent_path(root/L".incoming-copy");
    const auto orphan=root/L".incoming-copy";
    protected_dir(orphan);
    {auto marker=new_file(orphan/L"keep.txt");write_bytes(marker.value,"keep",4);}
    require(!backend->stage_incoming(initial,*proof)&&backend->read().status==txn::ReadStatus::absent,
            "existing scratch was silently replaced or acknowledged");
    {std::uint64_t bytes=0;auto marker=source_handle(orphan/L"keep.txt",bytes);
      require(read_bounded(marker.value,bytes)=="keep","existing scratch evidence changed");}
    absent_path(root/L"staged");
    // Dispose only the fixture-owned marker and directory created above.
    require(DeleteFileW((orphan/L"keep.txt").c_str())&&RemoveDirectoryW(orphan.c_str()),"fixture scratch cleanup");
    require(backend->stage_incoming(initial,*proof)&&!backend->stage_incoming(initial,*proof),
            "authentic incoming import or repeated import refusal");
    require(backend->read().status==txn::ReadStatus::absent&&observer.inspect().absent()&&
            VerifiedGeneration::open(root/L"staged",kRenamedDigest).has_value(),"import changed journal/registry or payload");
    absent_path(root/L".incoming-copy");
    require(txn::begin(*backend,initial)==txn::TickResult::progressed,"fresh begin");
    drive_terminal(*backend);
    const auto result=backend->read();
    require(result.record&&result.record->phase==Phase::committed&&observer.inspect().registered()&&
            VerifiedGeneration::open(root/L"active",kRenamedDigest).has_value(),"real fresh committed registration");
    terminal=*result.record;absent_path(root/L"staged");absent_path(root/L"parked");
  }
  {
    native::NativeRegistrationPort port(std::string(kRenamedDigest),"-");
    session::GenerationEffects effects(std::string(kRenamedDigest),"-",port);
    auto backend=session::LeasedBackend::open(parent,effects);
    require(port.ready()&&backend&&txn::matches(backend->read(),terminal),"remove session terminal evidence");
    const Record remove{Operation::remove,Direction::forward,Phase::ready,0,
        std::string(32,'6'),std::string(kRenamedDigest),"-"};
    const auto old=journal_bytes(root);
    require(!backend->stage_incoming(remove,*proof)&&journal_bytes(root)==old,
            "remove action was allowed to import");
    require(backend->rollover(terminal,remove)==txn::TickResult::progressed,"real fresh to remove rollover");
    drive_terminal(*backend);
    const auto result=backend->read();
    require(result.record&&result.record->phase==Phase::committed&&observer.inspect().absent(),"real remove committed");
    terminal=*result.record;absent_path(root/L"active");absent_path(root/L"parked");absent_path(root/L"staged");
  }
  {
    native::NativeRegistrationPort port("-",std::string(kRenamedDigest));
    session::GenerationEffects effects("-",std::string(kRenamedDigest),port);
    auto backend=session::LeasedBackend::open(parent,effects);
    require(port.ready()&&backend&&txn::matches(backend->read(),terminal),"reinstall session terminal evidence");
    const Record fresh{Operation::fresh,Direction::forward,Phase::ready,0,
        std::string(32,'8'),"-",std::string(kRenamedDigest)};
    require(backend->stage_incoming(fresh,*proof)&&backend->rollover(terminal,fresh)==txn::TickResult::progressed,
            "real removed to fresh imported rollover");
    for(unsigned tick=0;tick<30;++tick){
      const auto state=backend->read();
      require(state.record.has_value(),"real reinstall journal absent");
      if(state.record->phase==Phase::ready&&state.record->completed==step_count(Operation::fresh))break;
      require(txn::advance(*backend)==txn::TickResult::progressed&&tick!=29,"real reinstall forward step");
    }
    require(observer.inspect().registered(),"real reinstall never registered");
    require(txn::request_rollback(*backend)==txn::TickResult::progressed,"real reinstall explicitly revert");
    drive_terminal(*backend);
    const auto result=backend->read();
    require(result.record&&result.record->phase==Phase::reverted&&observer.inspect().absent(),"real reinstall reverted");
    absent_path(root/L"active");absent_path(root/L"parked");absent_path(root/L"staged");
  }
  std::uint64_t marker_size=0;auto sentinel=source_handle(coexist/L"keep.txt",marker_size);
  require(read_bounded(sentinel.value,marker_size)=="keep","unrelated coexistence sentinel changed");
  // Source proof must still authenticate, and the unrelated sentinel survives.
  require(VerifiedGeneration::open(source,kRenamedDigest).has_value(),"source proof changed");
  std::cout<<"Real leased 85/85 incoming import, fresh commit, terminal rollover/remove, reinstall rollback, unchanged source and coexistence sentinel PASS\n";
}
#endif

#endif

#endif

int main(){
  fs::path owned;
  try{
    require(environment(L"GITHUB_ACTIONS")==L"true"&&environment(L"RUNNER_OS")==L"Windows"&&
            environment(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
            environment(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME","hosted fixture only");
    const auto runner=fs::path(environment(L"RUNNER_TEMP"));
    const auto candidate=runner/(L"hagemi-047-move-"+std::to_wstring(GetCurrentProcessId())+
                               L"-"+std::to_wstring(GetTickCount64()));
    require(CreateDirectoryW(candidate.c_str(),nullptr)!=FALSE,"exclusive fixture ownership");
    owned=candidate;
#ifdef HAGEMI_REAL_PREVIEW_REGISTRATION
    const HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    require(SUCCEEDED(hr),"COM initialize");
    struct Uninitialize{~Uninitialize(){CoUninitialize();}} uninit;
#ifdef HAGEMI_INCOMING_IMPORT_FIXTURE
    run_import_fault(owned/L"import-copy-fault",runner/L"hagemi-047-staging",StageFaultEffects::Fault::none);
    run_import_fault(owned/L"import-journal-drift",runner/L"hagemi-047-staging",StageFaultEffects::Fault::journal_drift);
    run_import_fault(owned/L"import-pre-publication-observation-fault",runner/L"hagemi-047-staging",StageFaultEffects::Fault::pre_import_observation);
    run_import_fault(owned/L"import-observation-fault",runner/L"hagemi-047-staging",StageFaultEffects::Fault::post_publish_observation);
    run_import_lifecycle(owned/L"import-lifecycle",runner/L"hagemi-047-staging");
#elif defined(HAGEMI_NATIVE_PORT_FIXTURE)
    run_native_port_boundaries(owned/L"port-boundaries",runner/L"hagemi-047-staging");
    run_coordinated_native(owned/L"port-pair",runner/L"hagemi-047-staging",false);
    run_coordinated_native(owned/L"port-fault",runner/L"hagemi-047-staging",true);
    run_coordinated_native(owned/L"port-poison",runner/L"hagemi-047-staging",true,true);
#else
    run_real_registration(owned/L"HagemiIME",runner/L"hagemi-047-staging");
#endif
#else
    source_guard_probe(owned,runner/L"hagemi-047-junction"/L"alias");
    run(owned/L"HagemiIME",runner/L"hagemi-047-staging");
#endif
    require(fs::remove_all(owned)>0,"owned fixture cleanup");owned.clear();
    return 0;
  }catch(const std::exception& e){
#ifdef HAGEMI_REAL_PREVIEW_REGISTRATION
    // On uncertain registry effects retain the active DLLs, journal and
    // entire isolated fixture. The hosted runner owns emergency disposal.
    std::cerr<<"native fixture retained for hosted runner disposal\n";
#else
    if(!owned.empty()){std::error_code ignored;fs::remove_all(owned,ignored);}
#endif
    std::cerr<<e.what()<<'\n';return 1;
  }
}
