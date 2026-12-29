#pragma once
#ifdef _WIN32
#include "../installer_root/windows_install_lease.hpp"
#include "windows_program_files_parent.hpp"
#include "windows_runtime_ready_store.hpp"
#include "../installer_journal/windows_record_store.hpp"
#include "../installer_transaction/coordinator.hpp"
#include "../installer_generation/windows_generation_import.hpp"
#include <sddl.h>
#include <memory>
#include <stdexcept>

namespace hagemi::installer_session {
namespace detail {
namespace fs=std::filesystem;
using hagemi::installer_root::ProtectedRoot;
using hagemi::installer_root::InstallLease;
using hagemi::installer_root::detail::Handle;
using hagemi::installer_root::detail::SecurityMemory;
struct Descriptor {
  SecurityMemory memory;
  SECURITY_ATTRIBUTES attributes{};
  bool initialize(const wchar_t* s){
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(s,SDDL_REVISION_1,&memory.value,nullptr))return false;
    attributes={static_cast<DWORD>(sizeof(attributes)),memory.value,FALSE};return true;
  }
};
inline bool unnamed_stream_only(const fs::path& path,bool directory){
  WIN32_FIND_STREAM_DATA data{};
  const auto find=FindFirstStreamW(path.c_str(),FindStreamInfoStandard,&data,0);
  if(find==INVALID_HANDLE_VALUE)return directory&&GetLastError()==ERROR_HANDLE_EOF;
  bool seen=false,valid=true;
  do{
    if(seen||std::wstring_view(data.cStreamName)!=L"::$DATA"){valid=false;break;}
    seen=true;
  }while(FindNextStreamW(find,&data));
  if(valid&&GetLastError()!=ERROR_HANDLE_EOF)valid=false;
  FindClose(find);return valid&&seen;
}
inline bool empty_directory(const fs::path& root){
  WIN32_FIND_DATAW data{};
  const auto find=FindFirstFileW((root/L"*").c_str(),&data);
  if(find==INVALID_HANDLE_VALUE)return GetLastError()==ERROR_FILE_NOT_FOUND;
  bool empty=true;
  do {
    const std::wstring_view name(data.cFileName);
    if(name!=L"."&&name!=L".."){empty=false;break;}
  }while(FindNextFileW(find,&data));
  if(empty&&GetLastError()!=ERROR_NO_MORE_FILES)empty=false;
  FindClose(find);return empty;
}
inline bool private_empty_lock(ProtectedRoot& root,const fs::path& lock_path){
  const auto handle=root.hold_payload(L"hagemi-install.lock");
  if(!handle)return false;
  LARGE_INTEGER size{};
  if(!GetFileSizeEx(*handle,&size)||size.QuadPart!=0||
     !hagemi::installer_root::detail::protected_security(*handle,true)||!unnamed_stream_only(lock_path,false))return false;
  // Specifically reject even read access for unrelated identities; an
  // unprivileged opener should not be able to impede the install lease.
  PSID owner=nullptr;PACL dacl=nullptr;SecurityMemory descriptor;
  if(GetSecurityInfo(*handle,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
                     &owner,nullptr,&dacl,nullptr,&descriptor.value)!=ERROR_SUCCESS||!dacl)return false;
  for(DWORD i=0;i<dacl->AceCount;++i){
    void* raw=nullptr;
    if(!GetAce(dacl,i,&raw)||!raw)return false;
    const auto* header=static_cast<const ACE_HEADER*>(raw);
    if(header->AceType==ACCESS_ALLOWED_ACE_TYPE){
      const auto* ace=static_cast<const ACCESS_ALLOWED_ACE*>(raw);
      if(!hagemi::installer_root::detail::trusted_sid(const_cast<DWORD*>(&ace->SidStart)))return false;
    }
  }
  return true;
}
} // namespace detail

// A narrow adapter from the proven coordinator to the durable Windows
// record store. All reads/writes occur while the stable root lock is held.
// Effects receive a synchronous, non-owning reference to this session's
// actual lease, never a second acquired lock or a caller-supplied root.
// Implementations must not retain the reference or use it asynchronously.
// The effects object must outlive the session. It must authenticate
// generations and registration identities independently; no actual
// privileged effects are enabled by this adapter.
class Effects {
 public:
  virtual ~Effects()=default;
  virtual std::optional<hagemi::install_journal::Snapshot> observe(
      const detail::InstallLease&,const hagemi::install_journal::Record&)=0;
  virtual void apply(const detail::InstallLease&,const hagemi::install_journal::Record&,hagemi::install_journal::Step)=0;
  virtual void cleanup(const detail::InstallLease&,const hagemi::install_journal::Record&)=0;
};
class LeasedBackend final : public hagemi::installer_transaction::Backend {
 public:
  LeasedBackend(const LeasedBackend&)=delete;
  LeasedBackend& operator=(const LeasedBackend&)=delete;
  LeasedBackend(LeasedBackend&&)=delete;
  LeasedBackend& operator=(LeasedBackend&&)=delete;

  static std::unique_ptr<LeasedBackend> open(const std::filesystem::path& trusted_parent,Effects& effects) noexcept {
    try{
      auto held_parent=detail::ProtectedRoot::open(trusted_parent);
      if(!held_parent)return {};
      auto lease=provision_under_held_parent(trusted_parent);
      if(!lease)return {};
      return std::unique_ptr<LeasedBackend>(new LeasedBackend(trusted_parent/L"HagemiIME",std::move(*lease),effects));
    }catch(...){return {};}
  }
  // Future elevated installer entry point: no caller-controlled target path.
  // Do not call until the installer supplies independently validated effects
  // and the authenticated release manifest. This only provisions the stable
  // private container/lease; no installer executable calls it yet.
  static std::unique_ptr<LeasedBackend> open_program_files(Effects& effects) noexcept {
    try{
      if(!program_files_detail::elevated_installer())return {};
      auto parent=ProgramFilesParent::open();
      if(!parent)return {};
      auto lease=provision_under_held_parent(parent->path());
      if(!lease)return {};
      return std::unique_ptr<LeasedBackend>(new LeasedBackend(parent->path()/L"HagemiIME",std::move(*lease),effects));
    }catch(...){return {};}
  }
  // Explicit adoption of a fresh transaction after terminal cleanup. No
  // effect or cleanup is invoked; the new transaction's independent trust
  // pair is supplied by its Effects implementation. Re-observe under the
  // held lease, require the complete exact initial layout and replace the
  // terminal record with one atomic compare-and-swap.
  hagemi::installer_transaction::TickResult rollover(
      const hagemi::install_journal::Record& terminal,
      const hagemi::install_journal::Record& initial) noexcept {
    using namespace hagemi::install_journal;
    using hagemi::installer_transaction::TickResult;
    using hagemi::installer_transaction::matches;
    try {
      if(!lease_.held_root_path()||!matches(read(),terminal)||
         !legal_successor(std::nullopt,initial))return TickResult::blocked;
      const auto retained=terminal_active_digest(terminal);
      if(!retained||*retained!=initial.previous_digest||
         terminal.nonce==initial.nonce)return TickResult::blocked;
      // Unlike normal observe(), an initial rollover record is not yet
      // persisted. Only this exact terminal-bound transition may ask the
      // effects observer to authenticate that candidate layout.
      const auto observed=effects_.observe(lease_,initial);
      if(!observed||recover(initial,*observed)!=Recovery::persist_intent||
         !matches(read(),terminal))return TickResult::blocked;
      const auto convert=[&](Image image)->std::string {
        if(image==Image::absent)return "-";
        if(image==Image::previous)return initial.previous_digest;
        if(image==Image::incoming)return initial.incoming_digest;
        throw std::runtime_error("untrusted rollover image");
      };
      const DigestSnapshot evidence{convert(observed->active),convert(observed->parked),
                                    convert(observed->staged),convert(observed->registration)};
      if(!legal_terminal_rollover(terminal,initial,evidence)||
         effects_.observe(lease_,initial)!=observed||!matches(read(),terminal))
        return TickResult::blocked;
      // A previously published marker must be invalidated before replacing
      // the terminal journal or doing any effect. A held ordinary reader
      // blocks this operation; the private journal remains untouched.
      if(!runtime_ready_store::invalidate(lease_,retained)||
         effects_.observe(lease_,initial)!=observed||!matches(read(),terminal))
        return TickResult::blocked;
      return store_.write_rollover(terminal,initial,evidence)==WriteState::applied&&matches(read(),initial)
          ?TickResult::progressed:TickResult::blocked;
    }catch(...){return TickResult::blocked;}
  }
  // Stage authenticated incoming bytes using this exact session's existing
  // lease, before the first durable record/terminal rollover. No caller may
  // supply a destination or borrow the lease. A failed/ambiguous staging
  // action is never treated as permission to begin/replay a transaction.
  bool stage_incoming(const hagemi::install_journal::Record& initial,
                      const hagemi::installer_generation::VerifiedGeneration& source)noexcept {
    using namespace hagemi::install_journal;
    using namespace hagemi::installer_transaction;
    try {
      if(!lease_.held_root_path()||!legal_successor(std::nullopt,initial)||
         initial.operation==Operation::remove||!source.held_manifest_digest()||
         *source.held_manifest_digest()!=initial.incoming_digest)return false;
      const auto current=read();
      if(current.status==ReadStatus::absent){
        if(current.record||initial.operation!=Operation::fresh)return false;
      }else if(current.status==ReadStatus::present&&current.record){
        const auto retained=terminal_active_digest(*current.record);
        if(!retained||*retained!=initial.previous_digest||current.record->nonce==initial.nonce)return false;
      }else return false;
      const auto unchanged=[&](){
        const auto actual=read();
        return current.status==ReadStatus::absent?
          actual.status==ReadStatus::absent&&!actual.record:
          current.record&&matches(actual,*current.record);
      };
      const auto observed=effects_.observe(lease_,initial);
      const auto active=initial.operation==Operation::fresh?Image::absent:Image::previous;
      if(!observed||observed->active!=active||observed->registration!=active||
         observed->parked!=Image::absent||observed->staged!=Image::absent||
         !unchanged()||effects_.observe(lease_,initial)!=observed||!unchanged())return false;
      if(!runtime_ready_store::invalidate(lease_,initial.previous_digest)||
         !unchanged()||effects_.observe(lease_,initial)!=observed||!unchanged())return false;
      if(!hagemi::installer_generation::import_incoming_generation(lease_,source,initial.incoming_digest))return false;
      const auto published=effects_.observe(lease_,initial);
      return unchanged()&&published&&recover(initial,*published)==Recovery::persist_intent;
    }catch(...){return false;}
  }
  hagemi::installer_transaction::Readback read() override {
    using namespace hagemi::install_journal;
    using hagemi::installer_transaction::ReadStatus;
    auto r=store_.read();
    if(r.state==ReadState::absent)return {ReadStatus::absent,std::nullopt};
    if(r.state==ReadState::valid_record&&r.record)return {ReadStatus::present,std::move(r.record)};
    return {ReadStatus::blocked,std::nullopt};
  }
  hagemi::installer_transaction::PersistStatus persist(const std::optional<hagemi::install_journal::Record>& current,
                                                       const hagemi::install_journal::Record& next) override{
    using hagemi::installer_transaction::PersistStatus;
    using hagemi::install_journal::WriteState;
    if(!ready_absent())return PersistStatus::refused;
    switch(store_.write(current,next)){
      case WriteState::applied:return PersistStatus::applied;
      case WriteState::refused:return PersistStatus::refused;
      case WriteState::ambiguous:return PersistStatus::ambiguous;
    }
    return PersistStatus::ambiguous;
  }
  std::optional<hagemi::install_journal::Snapshot> observe(const hagemi::install_journal::Record& r) override {
    using namespace hagemi::install_journal;
    using hagemi::installer_transaction::ReadStatus;
    if(!lease_.held_root_path()||!valid(r))return std::nullopt;
    const auto actual=read();
    // begin() may observe a valid initial record before the first write;
    // all later observations are bound to the exact persisted record.
    if(!hagemi::installer_transaction::matches(actual,r)&&
       !(actual.status==ReadStatus::absent&&!actual.record&&legal_successor(std::nullopt,r)))
      return std::nullopt;
    return effects_.observe(lease_,r);
  }
  void apply(const hagemi::install_journal::Record& r,hagemi::install_journal::Step s) override{
    using namespace hagemi::install_journal;
    const auto observed=observe(r);
    if(!hagemi::installer_transaction::matches(read(),r)||!observed||pending_step(r)!=s||
       (recover(r,*observed)!=Recovery::execute_forward&&recover(r,*observed)!=Recovery::execute_reverse))
      throw std::runtime_error("effect does not match durable record and observed state");
    if(!ready_absent())throw std::runtime_error("runtime readiness must be absent before effects");
    effects_.apply(lease_,r,s);
  }
  void cleanup(const hagemi::install_journal::Record& r) override {
    const auto observed=observe(r);
    if(!hagemi::installer_transaction::matches(read(),r)||!observed||
       hagemi::install_journal::recover(r,*observed)!=hagemi::install_journal::Recovery::cleanup_ready)
      throw std::runtime_error("cleanup does not match durable terminal record and observed state");
    if(!ready_absent())throw std::runtime_error("runtime readiness must be absent before cleanup");
    effects_.cleanup(lease_,r);
  }
  // Publish only a durable, fully cleaned terminal state with exact fresh
  // observer readback. This does not use the marker as evidence, expose
  // the private journal or modify the installed generation.
  bool publish_runtime_ready(const hagemi::install_journal::Record& terminal) noexcept {
    using namespace hagemi::install_journal;
    using hagemi::installer_transaction::matches;
    try{
      if(!lease_.held_root_path()||!matches(read(),terminal))return false;
      const auto observed=effects_.observe(lease_,terminal);
      if(!observed||recover(terminal,*observed)!=Recovery::done||
         !terminal_active_digest(terminal))return false;
      const auto convert=[&](Image i)->std::string{
        if(i==Image::absent)return "-";
        if(i==Image::previous)return terminal.previous_digest;
        if(i==Image::incoming)return terminal.incoming_digest;
        throw std::runtime_error("untrusted readiness image");
      };
      const DigestSnapshot evidence{convert(observed->active),convert(observed->parked),
          convert(observed->staged),convert(observed->registration)};
      if(effects_.observe(lease_,terminal)!=observed||!matches(read(),terminal))return false;
      if(!runtime_ready_store::publish(lease_,terminal,evidence))return false;
      return matches(read(),terminal)&&effects_.observe(lease_,terminal)==observed;
    }catch(...){return false;}
  }
 private:
  bool ready_absent() noexcept{
    try{
      const auto ready=runtime_ready_store::read(lease_);
      return ready.state==runtime_ready::ReadState::absent&&!ready.record;
    }catch(...){return false;}
  }
  static std::optional<detail::InstallLease> provision_under_held_parent(const std::filesystem::path& parent){
    using namespace detail;
    // Internal only: the caller holds either the protected isolated parent or
    // the OS-selected, authenticated Program Files parent throughout provisioning.
    const auto root=parent/L"HagemiIME";
    Descriptor root_descriptor;
    if(!root_descriptor.initialize(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)"))
      return std::nullopt;
    if(!CreateDirectoryW(root.c_str(),&root_descriptor.attributes)&&GetLastError()!=ERROR_ALREADY_EXISTS)
      return std::nullopt;
    auto root_guard=ProtectedRoot::open(root);
    if(!root_guard||!unnamed_stream_only(root,true))return std::nullopt;
    const auto lock=root/L"hagemi-install.lock";
    const auto attrs=GetFileAttributesW(lock.c_str());
    if(attrs==INVALID_FILE_ATTRIBUTES){
      if(GetLastError()!=ERROR_FILE_NOT_FOUND||!empty_directory(root))return std::nullopt;
      Descriptor lock_descriptor;
      if(!lock_descriptor.initialize(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)"))return std::nullopt;
      {
        Handle h(CreateFileW(lock.c_str(),GENERIC_WRITE,0,&lock_descriptor.attributes,CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
        if(!h.valid()){
          const auto error=GetLastError();
          if(error!=ERROR_FILE_EXISTS&&error!=ERROR_ALREADY_EXISTS)return std::nullopt;
        }else if(!FlushFileBuffers(h.value))return std::nullopt;
      }
    }
    if(!private_empty_lock(*root_guard,lock))return std::nullopt;
    // The temporary guards hold the actual parent/root and lock identity until
    // the long-lived InstallLease has taken its own guarded reference.
    return InstallLease::try_acquire(root);
  }
  LeasedBackend(std::filesystem::path root,detail::InstallLease lease,Effects& effects)
      :lease_(std::move(lease)),store_(std::move(root),hagemi::install_journal::StoreSecurity::protected_product),effects_(effects){}
  detail::InstallLease lease_;
  hagemi::install_journal::WindowsRecordStore store_;
  Effects& effects_;
};
} // namespace hagemi::installer_session
#endif
