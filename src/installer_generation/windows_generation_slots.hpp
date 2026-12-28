#pragma once
#ifdef _WIN32
#include "windows_verify_generation.hpp"
#include "../installer_root/windows_install_lease.hpp"
#include "../installer_journal/windows_record_store.hpp"

namespace hagemi::installer_generation {
namespace slot_detail {
using namespace hagemi::install_journal;
namespace fs=std::filesystem;
struct VerifiedSlot {
  Image image=Image::foreign;
  std::optional<VerifiedGeneration> proof;
};
inline VerifiedSlot inspect(const fs::path& p,const Record& r){
  const auto attributes=GetFileAttributesW(p.c_str());
  if(attributes==INVALID_FILE_ATTRIBUTES)
    return {GetLastError()==ERROR_FILE_NOT_FOUND?Image::absent:Image::foreign,std::nullopt};
  if(!(attributes&FILE_ATTRIBUTE_DIRECTORY)||(attributes&FILE_ATTRIBUTE_REPARSE_POINT))
    return {};
  if(r.previous_digest!="-"){
    auto proof=VerifiedGeneration::open(p,r.previous_digest);
    if(proof)return {Image::previous,std::move(proof)};
  }
  if(r.incoming_digest!="-"){
    auto proof=VerifiedGeneration::open(p,r.incoming_digest);
    if(proof)return {Image::incoming,std::move(proof)};
  }
  return {};
}
struct HeldSlots{
  VerifiedSlot active,parked,staged;
  Snapshot snapshot(Image registration)const noexcept{
    return {active.image,parked.image,staged.image,registration};
  }
};
inline HeldSlots inspect_all(const fs::path& root,const Record& r){
  return {inspect(root/L"active",r),inspect(root/L"parked",r),inspect(root/L"staged",r)};
}
inline bool exact_journal(const WindowsRecordStore& store,const Record& r){
  const auto actual=store.read();
  return actual.state==ReadState::valid_record&&actual.record&&same_record(*actual.record,r);
}
} // namespace slot_detail

enum class MoveOutcome { refused, moved, ambiguous };

// Real same-container directory transition for the installer coordinator.
// The caller must authenticate the two manifest digests independently of
// the directory contents, bind the lease to the intended protected product,
// and provide a genuine read-only registration observer. No production
// executable invokes this slice. This routine never deletes or overwrites
// a generation and has no automatic retry or privilege elevation.
template<class RegistrationObserver>
MoveOutcome apply_generation_move(const hagemi::installer_root::InstallLease& lease,
    const hagemi::install_journal::Record& r,
    std::string_view trusted_previous,std::string_view trusted_incoming,
    RegistrationObserver&& observe_registration) noexcept{
  using namespace slot_detail;
  try{
    const auto* root=lease.held_root_path();
    if(!root||root->filename()!=L"HagemiIME"||!valid(r)||
       r.previous_digest!=trusted_previous||r.incoming_digest!=trusted_incoming)
      return MoveOutcome::refused;
    const auto step=pending_step(r);
    if(!step||(*step!=Step::retire_previous&&*step!=Step::publish_incoming))
      return MoveOutcome::refused;
    WindowsRecordStore store(*root,StoreSecurity::protected_product);
    if(!exact_journal(store,r))return MoveOutcome::refused;
    const auto before_registration=observe_registration();
    if(!before_registration||*before_registration!=Image::absent)return MoveOutcome::refused;
    auto held=inspect_all(*root,r);
    const auto before=held.snapshot(*before_registration);
    const auto action=recover(r,before);
    if(action!=Recovery::execute_forward&&action!=Recovery::execute_reverse)
      return MoveOutcome::refused;
    const bool forward=action==Recovery::execute_forward;
    const bool retire=*step==Step::retire_previous;
    const auto source_name=retire?(forward?L"active":L"parked"):(forward?L"staged":L"active");
    const auto target_name=retire?(forward?L"parked":L"active"):(forward?L"active":L"staged");
    const auto source=*root/source_name,target=*root/target_name;
    // Keep all proofs through the last journal, registration and destination
    // checks. The source proof is released immediately before the rename.
    if(observe_registration()!=before_registration||!exact_journal(store,r))
      return MoveOutcome::refused;
    const auto attrs=GetFileAttributesW(target.c_str());
    if(attrs!=INVALID_FILE_ATTRIBUTES||GetLastError()!=ERROR_FILE_NOT_FOUND)
      return MoveOutcome::refused;
    // Only the source protection must be released to permit this rename.
    // The product operation lease and all other proofs remain held.
    if(retire){if(forward)held.active.proof.reset();else held.parked.proof.reset();}
    else{if(forward)held.staged.proof.reset();else held.active.proof.reset();}
    // No replace, no cross-volume copy, no delete. If Windows reports
    // failure the caller reconciles durable intent against observed state.
    if(!MoveFileExW(source.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH))
      return MoveOutcome::ambiguous;
    // Verify entire post-move inventories first. Only then observe current
    // registration and re-read the durable intent immediately before return.
    auto after=inspect_all(*root,r);
    if(!exact_journal(store,r))return MoveOutcome::ambiguous;
    const auto after_registration=observe_registration();
    if(!after_registration||*after_registration!=Image::absent||!exact_journal(store,r))
      return MoveOutcome::ambiguous;
    return recover(r,after.snapshot(*after_registration))==Recovery::record_completion
      ?MoveOutcome::moved:MoveOutcome::ambiguous;
  }catch(...){return MoveOutcome::ambiguous;}
}
} // namespace hagemi::installer_generation
#endif
