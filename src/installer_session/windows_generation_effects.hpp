#pragma once
#ifdef _WIN32
#include "windows_installer_session.hpp"
#include "registration_evidence.hpp"
#include "../installer_generation/windows_generation_cleanup.hpp"
#include <utility>

namespace hagemi::installer_session {
// An implementation must use the exact fixed active DLL paths under this
// lease, and perform the paired product registration transaction. It must
// not retain either borrowed object or start asynchronous effects. The
// concrete native port is deliberately not enabled by this adapter.
class RegistrationPort {
 public:
  using Lease=hagemi::installer_root::InstallLease;
  using Proof=hagemi::installer_generation::VerifiedGeneration;
  virtual ~RegistrationPort()=default;
  virtual hagemi::installer::Snapshot inspect(const Lease&)=0;
  virtual hagemi::installer::Result apply_pair(const Lease&,const Proof&,
      hagemi::installer::Request)=0;
};

// Bind independently authenticated manifest digests to one transaction.
// The journal and files are evidence, not sources of trusted digests.
// No entry point enables production effects in this slice.
class GenerationEffects final : public Effects {
 public:
  using Lease=hagemi::installer_root::InstallLease;
  using Record=hagemi::install_journal::Record;
  using Snapshot=hagemi::install_journal::Snapshot;
  using Step=hagemi::install_journal::Step;
  using Image=hagemi::install_journal::Image;
  GenerationEffects(std::string previous,std::string incoming,RegistrationPort& port)
      :previous_(std::move(previous)),incoming_(std::move(incoming)),port_(port){}
  GenerationEffects(const GenerationEffects&)=delete;
  GenerationEffects& operator=(const GenerationEffects&)=delete;

  std::optional<Snapshot> observe(const Lease& lease,const Record& r) override {
    using namespace hagemi::installer_generation::slot_detail;
    const auto* root=checked_root(lease,r);
    if(!root)return std::nullopt;
    auto held=inspect_all(*root,r);
    return snapshot(lease,held);
  }

  void apply(const Lease& lease,const Record& r,Step step) override {
    using namespace hagemi::install_journal;
    using namespace hagemi::installer_generation;
    using namespace hagemi::installer_generation::slot_detail;
    const auto* root=checked_root(lease,r);
    if(!root||pending_step(r)!=step)fail();
    WindowsRecordStore store(*root,StoreSecurity::protected_product);
    if(!exact_journal(store,r))fail();
    if(step==Step::publish_incoming||step==Step::retire_previous){
      // The lower-level routine itself holds the source and other proofs
      // until the final checks and proves the complete post-move inventory.
      if(apply_generation_move(lease,r,previous_,incoming_,[&]{
        return active_registration(lease,r);
      })!=MoveOutcome::moved)fail();
      return;
    }
    auto held=inspect_all(*root,r);
    const auto before=snapshot(lease,held);
    if(!before||!held.active.proof||!exact_journal(store,r))fail();
    const auto action=recover(r,*before);
    if(action!=Recovery::execute_forward&&action!=Recovery::execute_reverse)fail();
    const bool forward=action==Recovery::execute_forward;
    const bool incoming=step==Step::register_incoming;
    // Register incoming forward / unregister incoming reverse;
    // unregister previous forward / register previous reverse.
    const auto expected_image=incoming?Image::incoming:Image::previous;
    const bool installing=incoming==forward;
    if(held.active.image!=expected_image||
       before->registration!=(installing?Image::absent:expected_image))fail();
    // Keep the actual verified active and other generations held across
    // both preflight and the synchronous paired registration call.
    const auto final=snapshot(lease,held);
    if(final!=before||!exact_journal(store,r))fail();
    const auto result=port_.apply_pair(lease,*held.active.proof,
        installing?hagemi::installer::Request::install:hagemi::installer::Request::uninstall);
    if(result!=hagemi::installer::Result::applied)fail();
    auto verified_after=inspect_all(*root,r);
    const auto after=snapshot(lease,verified_after);
    if(!after||!exact_journal(store,r)||recover(r,*after)!=Recovery::record_completion)fail();
  }

  void cleanup(const Lease& lease,const Record& r) override {
    using namespace hagemi::installer_generation;
    if(!checked_root(lease,r))fail();
    if(cleanup_terminal_generation(lease,r,previous_,incoming_,[&]{
      return active_registration(lease,r);
    })!=CleanupOutcome::cleaned)fail();
  }
 private:
  using Held=hagemi::installer_generation::slot_detail::HeldSlots;
  const std::string previous_,incoming_;
  RegistrationPort& port_;
  [[noreturn]] static void fail(){throw std::runtime_error("unconfirmed generation effect");}
  const std::filesystem::path* checked_root(const Lease& lease,const Record& r)const{
    const auto* root=lease.held_root_path();
    return root&&root->filename()==L"HagemiIME"&&hagemi::install_journal::valid(r)&&
           r.previous_digest==previous_&&r.incoming_digest==incoming_?root:nullptr;
  }
  std::optional<Snapshot> snapshot(const Lease& lease,const Held& held){
    if(held.active.image==Image::foreign||held.parked.image==Image::foreign||
       held.staged.image==Image::foreign)return std::nullopt;
    const auto image=registration_image(port_.inspect(lease),held.active.image);
    if(!image)return std::nullopt;
    return held.snapshot(*image);
  }
  std::optional<Image> active_registration(const Lease& lease,const Record& r){
    const auto* root=checked_root(lease,r);
    if(!root)return std::nullopt;
    // A cleanup can temporarily hold delete handles to the obsolete slot;
    // never try to re-open that slot here. The lower-level effect verifies
    // it separately and retains all non-obsolete proofs.
    auto active=hagemi::installer_generation::slot_detail::inspect(*root/L"active",r);
    return registration_image(port_.inspect(lease),active.image);
  }
};
} // namespace hagemi::installer_session
#endif
