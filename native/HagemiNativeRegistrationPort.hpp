#pragma once
#ifdef _WIN32
#include "HagemiRegistrationBackend.hpp"
#include "../src/installer_session/windows_generation_effects.hpp"
#include <string>
#include <string_view>

namespace hagemi::installer_registration_native {
// Synchronous bridge only; no public entry point invokes it. A caller owns
// the product session and independently authenticated previous/incoming
// digests. The registration mutex is held for this object's lifetime,
// including observations before/after directory effects. Do not retain
// borrowed lease/proof objects, or use the bridge on another thread.
class NativeRegistrationPort final : public hagemi::installer_session::RegistrationPort {
 public:
  NativeRegistrationPort(std::string previous,std::string incoming)
      :previous_(std::move(previous)),incoming_(std::move(incoming)){}
  NativeRegistrationPort(const NativeRegistrationPort&)=delete;
  NativeRegistrationPort& operator=(const NativeRegistrationPort&)=delete;
  bool ready()const noexcept {
    using hagemi::installer_generation::hex_sha;
    return GetCurrentThreadId()==owner_thread_&&lock_.acquired&&!poisoned_&&
        (previous_=="-"||hex_sha(previous_))&&(incoming_=="-"||hex_sha(incoming_))&&
        (previous_!="-"||incoming_!="-");
  }
  Snapshot inspect(const Lease& lease)override {
    try {
      const auto active=active_path(lease);
      if(active.empty())return unknown();
      // Absence is read from the native registry even when active is absent;
      // never infer registration absence from a missing directory.
      WindowsRegistrationObserver observer(active);
      return observer.inspect();
    }catch(...){return unknown();}
  }
  Result apply_pair(const Lease& lease,const Proof& proof,Request request)override {
    try {
      const auto active=active_path(lease);
      if(active.empty())return Result::refused;
      const auto* path=proof.held_root_path();
      const auto* digest=proof.held_manifest_digest();
      if(!path||*path!=active||!digest||
         (*digest!=previous_&&*digest!=incoming_)||
         !member(proof,"x64/HagemiIMEx64.dll")||!member(proof,"x86/HagemiIME.dll")||
         (request!=Request::install&&request!=Request::uninstall))return Result::refused;
      // The whole authenticated active inventory is held by the caller,
      // including both DLLs and all non-system dependencies. The underlying
      // backend also checks exact product filenames, PE machine and ownership.
      WindowsBackend backend(active);
      auto result=transact(backend,request);
#ifdef HAGEMI_REGISTRATION_FIXTURE
      failure_hits_+=backend.fixture_failure_hits();
#endif
#ifdef HAGEMI_NATIVE_PORT_FIXTURE
      // Only this isolated fixture can simulate uncertainty after the real
      // controlled fault has been successfully compensated. It deliberately
      // cannot inject registry mutations or leave partial registry state.
      if(fixture_uncertain_&&result==Result::failed_restored)result=Result::failed_not_restored;
#endif
      if(result==Result::failed_not_restored)poisoned_=true;
      return result;
    }catch(...){return Result::refused;}
  }
#ifdef HAGEMI_REGISTRATION_FIXTURE
  unsigned fixture_failure_hits()const noexcept{return failure_hits_;}
#endif
#ifdef HAGEMI_NATIVE_PORT_FIXTURE
  void fixture_report_uncertain_after_restoration()noexcept{fixture_uncertain_=true;}
#endif
 private:
  static Snapshot unknown()noexcept{
    return {Ownership::unknown,Ownership::unknown,Profile::unknown};
  }
  std::filesystem::path active_path(const Lease& lease)const {
    if(!ready())return {};
    const auto* root=lease.held_root_path();
    if(!root||root->filename()!=L"HagemiIME")return {};
    return *root/L"active";
  }
  static bool member(const Proof& proof,std::string_view path){
    for(const auto& f:proof.manifest().files)if(f.path==path)return true;
    return false;
  }
  const std::string previous_,incoming_;
  const DWORD owner_thread_=GetCurrentThreadId();
  RegistrationLock lock_;
  bool poisoned_=false;
#ifdef HAGEMI_REGISTRATION_FIXTURE
  unsigned failure_hits_=0;
#endif
#ifdef HAGEMI_NATIVE_PORT_FIXTURE
  bool fixture_uncertain_=false;
#endif
};
} // namespace hagemi::installer_registration_native
#endif
