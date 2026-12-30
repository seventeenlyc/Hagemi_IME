// Hosted-only first actual installation entry. No user-machine or public
// installer is enabled in this test slice; no service is launched elevated.
#include "payload.hpp"
#include "setup_transaction.hpp"
#include "../HagemiNativeRegistrationPort.hpp"
#include "../../src/installer_session/windows_installer_session.hpp"
#include <iostream>
#include <array>
#include <optional>
#include <string_view>
#ifdef HAGEMI_TRIAL_HOSTED_TEST
#include <tlhelp32.h>
#endif

#ifndef HAGEMI_HOSTED_SETUP_TEST
#error This test setup must not be built as a production entry
#endif
namespace fs=std::filesystem;
namespace se=hagemi::setup_embedded;
namespace session=hagemi::installer_session;
namespace native=hagemi::installer_registration_native;
namespace reg=hagemi::installer;
namespace txn=hagemi::installer_transaction;
using namespace hagemi::install_journal;

std::optional<Action> parse_action(int argc,wchar_t** argv){
  if(argc!=2)return std::nullopt;
  const std::wstring_view arg=argv[1];
  if(arg==L"--install")return Action::install;
  if(arg==L"--uninstall")return Action::remove;
  if(arg==L"--verify-payload")return Action::verify;
  return std::nullopt;
}
bool hosted_test() {
#if defined(HAGEMI_OWNER_TRIAL_BUILD) && defined(HAGEMI_TRIAL_HOSTED_TEST) && defined(HAGEMI_EMBEDDED_TRANSACTION_ONLY)
  // Owner-only review build: the OS manifest and the actual elevated-token
  // validation still apply. No environment variable can enable this mode.
  // Public distribution is disabled by the packaging policy, not this binary.
  return true;
#else
  return native::getenv_w(L"GITHUB_ACTIONS")==L"true"&&native::getenv_w(L"RUNNER_OS")==L"Windows"&&
         native::getenv_w(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
         native::getenv_w(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME";
#endif
}
std::optional<std::string> nonce(){
  std::array<unsigned char,16> bytes{};
  if(BCryptGenRandom(nullptr,bytes.data(),static_cast<ULONG>(bytes.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)return std::nullopt;
  std::string s;constexpr char hex[]="0123456789abcdef";
  for(auto b:bytes){s+=hex[b>>4];s+=hex[b&15];}return s;
}
bool terminal_done(session::LeasedBackend& backend,const Record& rec,Phase expected){
  const auto current=backend.read();
  if(!txn::matches(current,rec)||rec.phase!=expected)return false;
  const auto evidence=backend.observe(rec);
  return evidence&&recover(rec,*evidence)==Recovery::done;
}
bool drive(session::LeasedBackend& backend){
#ifndef HAGEMI_TRIAL_HOSTED_TEST
  // Hosted-only fault injection. Hold the authentic retired DLL after a
  // committed remove but before the real cleanup preflight. This branch is
  // compiled out of the owner trial and cannot change the target.
  const bool hold_retired=native::getenv_w(L"HAGEMI_HOSTED_SETUP_HOLD_RETIRED_DLL")==L"1";
#endif
  for(unsigned tick=0;tick<64;++tick){
#ifndef HAGEMI_TRIAL_HOSTED_TEST
    if(hold_retired){
      const auto current=backend.read();
      if(current.record&&current.record->operation==Operation::remove&&
         current.record->phase==Phase::committed&&
         current.record->previous_digest==se::generated::manifest_digest&&
         current.record->incoming_digest=="-"){
        const auto observed=backend.observe(*current.record);
        if(!observed||recover(*current.record,*observed)!=Recovery::cleanup_ready)throw std::runtime_error("hosted retired DLL fixture state");
        auto parent=session::ProgramFilesParent::open();
        if(!parent)throw std::runtime_error("hosted retired DLL fixture parent");
        se::Handle hold(CreateFileW((parent->path()/L"HagemiIME"/L"parked"/L"x64"/L"HagemiIMEx64.dll").c_str(),
                        GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
        if(!hold.valid())throw std::runtime_error("hosted retired DLL fixture hold");
        std::cout<<"Hosted fixture holds authentic retired x64 DLL without delete sharing\n";
        // A failed preflight must leave the exact terminal evidence intact.
        const auto result=txn::advance(backend);
        return result==txn::TickResult::done;
      }
    }
#endif
    const auto r=txn::advance(backend);
    if(r==txn::TickResult::done)return true;
    if(r!=txn::TickResult::progressed)return false;
  }
  return false;
}
// Only an exact, fully observed committed removal may recover a refused
// cleanup. A partial inventory (including a disposition failure mid-delete)
// stays blocked; no journal mutation, arbitrary path, or direct deletion.
bool committed_remove_cleanup_pending(session::LeasedBackend& backend,const Record& record,
                                      std::string_view digest){
  if(record.operation!=Operation::remove||record.phase!=Phase::committed||
     record.previous_digest!=digest||record.incoming_digest!="-"||
     !txn::matches(backend.read(),record))return false;
  const auto observed=backend.observe(record);
  return observed&&recover(record,*observed)==Recovery::cleanup_ready&&
         txn::matches(backend.read(),record);
}
Exit finish_new_transaction(session::LeasedBackend& backend,const Record& initial){
  if(drive(backend)){
    const auto r=backend.read();
    return r.record&&r.record->nonce==initial.nonce&&terminal_done(backend,*r.record,Phase::committed)?
           Exit::ok:Exit::blocked;
  }
  // Only a transaction this invocation actually began can request rollback.
  // A poisoned/unobservable state is deliberately not retried or erased.
  const auto r=backend.read();
  if(r.record&&r.record->nonce==initial.nonce&&initial.operation==Operation::remove&&
     committed_remove_cleanup_pending(backend,*r.record,initial.previous_digest))return Exit::cleanup_pending;
  if(!r.record||r.record->nonce!=initial.nonce||txn::request_rollback(backend)!=txn::TickResult::progressed||
     !drive(backend))return Exit::blocked;
  const auto terminal=backend.read();
  return terminal.record&&terminal.record->nonce==initial.nonce&&terminal_done(backend,*terminal.record,Phase::reverted)?
         Exit::reverted:Exit::blocked;
}
fs::path source_for(const session::ProgramFilesParent& parent,std::string_view id){
  return parent.path()/(L"HagemiIME.Payload-"+std::wstring(id.begin(),id.end()));
}
bool source_cleared(const session::ProgramFilesParent& parent,const Record& record,const se::Manifest& manifest){
  const auto source=source_for(parent,record.nonce);
  const auto attrs=GetFileAttributesW(source.c_str());
  if(attrs==INVALID_FILE_ATTRIBUTES)return GetLastError()==ERROR_FILE_NOT_FOUND;
  // Only fresh transactions with this exact embedded incoming image created a
  // source. Removal and foreign-version records never authorize its deletion.
  if(record.operation!=Operation::fresh||record.incoming_digest!=se::generated::manifest_digest)return false;
  return se::cleanup_owned(source,manifest);
}
Exit install(const session::ProgramFilesParent& parent,const se::Manifest& manifest){
  const std::string digest(se::generated::manifest_digest);
  native::NativeRegistrationPort port("-",digest);
  if(!port.ready())return Exit::blocked;
  session::GenerationEffects effects("-",digest,port);
  auto backend=session::LeasedBackend::open_program_files(effects);
  if(!backend)return Exit::blocked;
  const auto old=backend->read();
  if(old.status==txn::ReadStatus::blocked)return Exit::blocked;
  if(old.status==txn::ReadStatus::present){
    if(!old.record)return Exit::blocked;
    const auto retained=terminal_active_digest(*old.record);
    if(!retained)return Exit::blocked;
    if(*retained==digest){
      if(!terminal_done(*backend,*old.record,Phase::committed))return Exit::blocked;
      if(!source_cleared(parent,*old.record,manifest))return Exit::cleanup_pending;
      return backend->publish_runtime_ready(*old.record)?Exit::ok:Exit::blocked;
    }
    if(*retained!="-")return Exit::blocked; // no unproven prior version upgrade
    // Refuse an uncleared terminal layout before extracting a new source.
    // The new embedded digest is not independent trust for an old parked
    // image. Only the matching old uninstall entry may finish its cleanup.
    const auto root=parent.path()/L"HagemiIME";
    for(const auto leaf:{L"active",L"parked",L"staged",L".incoming-copy"}){
      if(GetFileAttributesW((root/leaf).c_str())!=INVALID_FILE_ATTRIBUTES||
         GetLastError()!=ERROR_FILE_NOT_FOUND)return Exit::blocked;
    }
    if(!source_cleared(parent,*old.record,manifest))return Exit::cleanup_pending;
  }
  const auto id=nonce();if(!id)return Exit::blocked;
  const Record first{Operation::fresh,Direction::forward,Phase::ready,0,*id,"-",digest};
  // Initial stage is outside the product container, under the independently
  // verified OS Program Files parent. No external directory parameter.
  const auto source=source_for(parent,*id);
  if(!se::extract_owned(source,manifest))return Exit::blocked;
  auto proof=se::VerifiedGeneration::open(source,digest);
  if(!proof||!backend->stage_incoming(first,*proof))return Exit::blocked;
  const auto began=old.status==txn::ReadStatus::absent?txn::begin(*backend,first):
      backend->rollover(*old.record,first);
  if(began!=txn::TickResult::progressed)return Exit::blocked;
  const auto result=finish_new_transaction(*backend,first);
  proof.reset();
  if(result==Exit::ok||result==Exit::reverted){
    // Test-only deterministic sharing conflict against the real authenticated
    // source. No deletion starts until all DELETE handles are validated.
#ifndef HAGEMI_TRIAL_HOSTED_TEST
    std::optional<se::Handle> block;
    if(native::getenv_w(L"HAGEMI_HOSTED_SETUP_HOLD_SOURCE")==L"1"){
      block.emplace(CreateFileW((source/se::win_detail::native_path(manifest.files.front().path)).c_str(),
                      GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
      if(!block->valid())return Exit::blocked;
    }
    if(!se::cleanup_owned(source,manifest))return Exit::cleanup_pending;
    if(block)return Exit::blocked; // test fault must not silently pass
#else
    if(!se::cleanup_owned(source,manifest))return Exit::cleanup_pending;
#endif
  }
  if(result==Exit::ok||result==Exit::reverted){
    const auto terminal=backend->read();
    if(!terminal.record||terminal.record->nonce!=first.nonce||
       !backend->publish_runtime_ready(*terminal.record))return Exit::blocked;
  }
  return result;
}
#ifdef HAGEMI_TRIAL_HOSTED_TEST
// Only a read-only observation, no process is stopped. Any matching-name
// process whose path cannot be authenticated is treated as indeterminate.
bool product_runtime_absent(const fs::path& root){
  using namespace hagemi::installer_root::detail;
  Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
  if(!snapshot.valid())return false;
  PROCESSENTRY32W item{};item.dwSize=sizeof(item);
  if(!Process32FirstW(snapshot.value,&item))return false;
  do{
    if(!equal_name(item.szExeFile,L"WeaselServer.exe")&&!equal_name(item.szExeFile,L"WeaselDeployer.exe"))continue;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,item.th32ProcessID));
    if(!process.value||!process.valid())return false;
    if(WaitForSingleObject(process.value,0)==WAIT_OBJECT_0)continue;
    wchar_t image[32768]{};DWORD size=32768;
    if(!QueryFullProcessImageNameW(process.value,0,image,&size))return false;
    const auto path=fs::path(std::wstring(image,size));
    if(!safe_absolute(path))return false;
    Handle file(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                            nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file.valid())return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if(GetFileType(file.value)!=FILE_TYPE_DISK||!GetFileInformationByHandle(file.value,&info)||
       (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)))return false;
    wchar_t canonical[32768]{};
    const auto n=GetFinalPathNameByHandleW(file.value,canonical,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!n||n>=32768)return false;
    for(const auto name:{L"WeaselServer.exe",L"WeaselDeployer.exe"}){
      if(equal_name(std::wstring_view(canonical,n),L"\\\\?\\"+(root/L"active"/L"x64"/name).wstring())||
         equal_name(std::wstring_view(canonical,n),L"\\\\?\\"+(root/L"active"/L"x86"/name).wstring()))return false;
    }
  }while(Process32NextW(snapshot.value,&item));
  return GetLastError()==ERROR_NO_MORE_FILES;
}
#endif
Exit uninstall(const session::ProgramFilesParent& parent,const se::Manifest& manifest){
  const std::string digest(se::generated::manifest_digest);
  const auto root=parent.path()/L"HagemiIME";
  const auto attrs=GetFileAttributesW(root.c_str());
  if(attrs==INVALID_FILE_ATTRIBUTES){
    if(GetLastError()!=ERROR_FILE_NOT_FOUND)return Exit::blocked;
    native::NativeRegistrationPort probe(digest,"-");
    // No mutation and no provisioning for an absent machine. Read exact
    // product registration identity under the product registration gate.
    native::WindowsRegistrationObserver observer(root/L"active");
    return probe.ready()&&observer.inspect().absent()?Exit::ok:Exit::blocked;
  }
  if(!(attrs&FILE_ATTRIBUTE_DIRECTORY)||(attrs&FILE_ATTRIBUTE_REPARSE_POINT)||
     GetFileAttributesW((root/L"hagemi-install.lock").c_str())==INVALID_FILE_ATTRIBUTES)return Exit::blocked;
  native::NativeRegistrationPort port(digest,"-");
  if(!port.ready())return Exit::blocked;
  session::GenerationEffects effects(digest,"-",port);
  auto backend=session::LeasedBackend::open_program_files(effects);
  if(!backend)return Exit::blocked;
#ifdef HAGEMI_TRIAL_HOSTED_TEST
  // Gate enforced in the actual privileged entry, after registration gate
  // and product lease; it cannot be bypassed by calling the fixed verb.
  hagemi::installer_root::detail::Handle runtime_lock(
      CreateMutexW(nullptr,FALSE,L"Local\\HagemiIME.TrialLauncher.v1"));
  if(!runtime_lock.value||!runtime_lock.valid())return Exit::blocked;
  const auto wait=WaitForSingleObject(runtime_lock.value,0);
  if(wait!=WAIT_OBJECT_0){if(wait==WAIT_ABANDONED)ReleaseMutex(runtime_lock.value);return Exit::blocked;}
  struct UnlockRuntime{HANDLE h;~UnlockRuntime(){ReleaseMutex(h);}} held_runtime{runtime_lock.value};
  if(!product_runtime_absent(root))return Exit::runtime_present;
#endif
  const auto old=backend->read();
  if(old.status!=txn::ReadStatus::present||!old.record)return Exit::blocked;
  const auto retained=terminal_active_digest(*old.record);
  if(!retained)return Exit::blocked;
  if(*retained=="-"){
    // A retry uses the OLD exact embedded image, not a new installer or a
    // digest taken from an untrusted journal. No recovery on drifted state.
    const auto& record=*old.record;
    if(record.operation!=Operation::remove||record.phase!=Phase::committed||
       record.previous_digest!=digest||record.incoming_digest!="-")return Exit::blocked;
    if(!source_cleared(parent,record,manifest))return Exit::cleanup_pending;
    if(committed_remove_cleanup_pending(*backend,record,digest)){
      if(txn::advance(*backend)!=txn::TickResult::done)
        return committed_remove_cleanup_pending(*backend,record,digest)?Exit::cleanup_pending:Exit::blocked;
    }
    if(!terminal_done(*backend,record,Phase::committed))return Exit::blocked;
    return backend->publish_runtime_ready(*old.record)?Exit::ok:Exit::blocked;
  }
  if(*retained!=digest)return Exit::blocked;
  if(!source_cleared(parent,*old.record,manifest))return Exit::cleanup_pending;
  const auto id=nonce();if(!id)return Exit::blocked;
  const Record remove{Operation::remove,Direction::forward,Phase::ready,0,*id,digest,"-"};
  if(backend->rollover(*old.record,remove)!=txn::TickResult::progressed)return Exit::blocked;
  const auto result=finish_new_transaction(*backend,remove);
  if(result==Exit::ok||result==Exit::reverted){
    const auto terminal=backend->read();
    if(!terminal.record||terminal.record->nonce!=remove.nonce||
       !backend->publish_runtime_ready(*terminal.record))return Exit::blocked;
  }
  return result;
}
int invoke_fixed_setup(Action action){
  try{
    if(!hosted_test()||!session::program_files_detail::native_amd64())return static_cast<int>(Exit::denied);
    const auto manifest=se::validate_embedded();
    if(!manifest)return static_cast<int>(Exit::blocked);
    if(action==Action::verify){std::cout<<"Embedded preview "<<manifest->files.size()<<'/'<<se::kExpectedMemberCount<<" resources authenticated; no installation\n";return 0;}
    if(!session::program_files_detail::elevated_installer())return static_cast<int>(Exit::denied);
    const HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(hr))return static_cast<int>(Exit::denied);
    struct Uninitialize{~Uninitialize(){CoUninitialize();}} uninitialize;
    auto parent=session::ProgramFilesParent::open();
    if(!parent)return static_cast<int>(Exit::blocked);
    const auto result=action==Action::install?install(*parent,*manifest):uninstall(*parent,*manifest);
    std::cout<<"Hagemi hosted setup exit="<<static_cast<int>(result)<<'\n';
    return static_cast<int>(result);
  }catch(...){return static_cast<int>(Exit::blocked);}
}
#ifndef HAGEMI_EMBEDDED_TRANSACTION_ONLY
int wmain(int argc,wchar_t** argv){
  const auto action=parse_action(argc,argv);
  return action?invoke_fixed_setup(*action):static_cast<int>(Exit::invalid);
}
#endif
