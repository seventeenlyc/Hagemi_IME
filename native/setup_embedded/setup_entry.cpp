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
  return native::getenv_w(L"GITHUB_ACTIONS")==L"true"&&native::getenv_w(L"RUNNER_OS")==L"Windows"&&
         native::getenv_w(L"RUNNER_ENVIRONMENT")==L"github-hosted"&&
         native::getenv_w(L"GITHUB_REPOSITORY")==L"seventeenlyc/Hagemi_IME";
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
  for(unsigned tick=0;tick<64;++tick){
    const auto r=txn::advance(backend);
    if(r==txn::TickResult::done)return true;
    if(r!=txn::TickResult::progressed)return false;
  }
  return false;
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
      return source_cleared(parent,*old.record,manifest)?Exit::ok:Exit::cleanup_pending;
    }
    if(*retained!="-")return Exit::blocked; // no unproven prior version upgrade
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
  return result;
}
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
  const auto old=backend->read();
  if(old.status!=txn::ReadStatus::present||!old.record)return Exit::blocked;
  const auto retained=terminal_active_digest(*old.record);
  if(!retained)return Exit::blocked;
  if(*retained=="-"){
    if(!terminal_done(*backend,*old.record,Phase::committed))return Exit::blocked;
    return source_cleared(parent,*old.record,manifest)?Exit::ok:Exit::cleanup_pending;
  }
  if(*retained!=digest)return Exit::blocked;
  if(!source_cleared(parent,*old.record,manifest))return Exit::cleanup_pending;
  const auto id=nonce();if(!id)return Exit::blocked;
  const Record remove{Operation::remove,Direction::forward,Phase::ready,0,*id,digest,"-"};
  if(backend->rollover(*old.record,remove)!=txn::TickResult::progressed)return Exit::blocked;
  return finish_new_transaction(*backend,remove);
}
int invoke_fixed_setup(Action action){
  try{
    if(!hosted_test()||!session::program_files_detail::native_amd64())return static_cast<int>(Exit::denied);
    const auto manifest=se::validate_embedded();
    if(!manifest)return static_cast<int>(Exit::blocked);
    if(action==Action::verify){std::cout<<"Embedded preview 85/85 resources authenticated; no installation\n";return 0;}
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
