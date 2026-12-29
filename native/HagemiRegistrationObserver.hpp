#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <msctf.h>
#include <objbase.h>
#include <filesystem>
#include <array>
#include <vector>
#include <string>
#include <stdexcept>
#include <iostream>
#include <utility>
#include "HagemiProductIdentity.hpp"
#include "installer_registration/registration_transaction.hpp"

namespace hagemi::installer_registration_native {
using namespace hagemi::installer;
namespace fs = std::filesystem;
struct Key {
  HKEY h{};
  ~Key() { if (h) RegCloseKey(h); }
  Key()=default; Key(const Key&)=delete; Key& operator=(const Key&)=delete;
};
inline std::wstring guid_text(const GUID& id) {
  wchar_t s[40]{};
  if (StringFromGUID2(id,s,40)!=39) throw std::runtime_error("GUID conversion failed");
  return s;
}
inline bool equal_path(const std::wstring& a,const std::wstring& b) noexcept {
  return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
inline bool missing(LONG rc) { return rc==ERROR_FILE_NOT_FOUND || rc==ERROR_PATH_NOT_FOUND; }

inline std::wstring value(HKEY key,LPCWSTR name,bool& ok) {
  DWORD type=0, bytes=0;
  LONG rc=RegQueryValueExW(key,name,nullptr,&type,nullptr,&bytes);
  if (rc!=ERROR_SUCCESS || type!=REG_SZ || bytes<sizeof(wchar_t) ||
      bytes%sizeof(wchar_t) || bytes>65536) {ok=false;return {};}
  std::vector<wchar_t> out(bytes/sizeof(wchar_t));
  const DWORD expected=bytes;
  rc=RegQueryValueExW(key,name,nullptr,&type,reinterpret_cast<BYTE*>(out.data()),&bytes);
  if (rc!=ERROR_SUCCESS||type!=REG_SZ||bytes!=expected||out.back()!=L'\0') {ok=false;return {};}
  for (size_t i=0;i+1<out.size();++i) if (!out[i]) {ok=false;return {};}
  return std::wstring(out.data(),out.size()-1);
}

template<std::size_t N>
bool exact_subkeys(HKEY key,const std::array<std::wstring,N>& allowed) {
  std::array<bool,N> seen{};
  for (DWORD i=0;i<=N;++i) {
    wchar_t name[256]{};
    DWORD len=256;
    const LONG rc=RegEnumKeyExW(key,i,name,&len,nullptr,nullptr,nullptr,nullptr);
    if (rc==ERROR_NO_MORE_ITEMS) {
      for (bool found:seen) if (!found) return false;
      return true;
    }
    if (rc!=ERROR_SUCCESS) return false;
    const std::wstring actual(name,len);
    bool match=false;
    for (std::size_t j=0;j<N;++j) {
      if (!seen[j]&&equal_path(actual,allowed[j])) {seen[j]=true;match=true;break;}
    }
    if (!match) {
#ifdef HAGEMI_REGISTRATION_FIXTURE
      std::wcerr<<L"fixture unexpected TIP subkey: "<<actual<<L'\n';
#endif
      return false;
    }
  }
  return false;
}
// Weasel RegisterProfiles registers all five Chinese locales even when
// only hans is enabled. The hosted registry readback confirms this exact
// set in both views. No other language or profile GUID is owned.
inline const std::array<std::wstring,5> supported_languages{
    L"0x00000404",L"0x00000804",L"0x00000c04",L"0x00001004",L"0x00001404"};

// Read-only registry observation. The expected generation root is selected
// by a trusted caller; it can be absent during fresh install or after removal.
// A matching path is evidence of registry ownership, NOT proof of payload
// authenticity. The installer must independently verify its active image
// under the same authenticated root lease before using this result.
class WindowsRegistrationObserver {
 public:
  explicit WindowsRegistrationObserver(fs::path generation_root):root_(std::move(generation_root)),
    cls_(L"Software\\Classes\\CLSID\\" + guid_text(hagemi::identity::kTextService)),
    tip_(L"Software\\Microsoft\\CTF\\TIP\\" + guid_text(hagemi::identity::kTextService)) {
    if(!root_.is_absolute()||root_.root_name().wstring().size()!=2||
       root_.root_name().wstring()[1]!=L':'||!root_.has_relative_path())
      throw std::runtime_error("invalid expected generation root");
    for(const auto& part:root_.relative_path()){
      if(part.empty()||part==L"."||part==L".."||part.wstring().find(L':')!=std::wstring::npos)
        throw std::runtime_error("invalid expected generation component");
    }
  }
  Snapshot inspect() noexcept {
    try {return {owner(Arch::x64),owner(Arch::x86),profile()};}
    catch(...) {return {Ownership::unknown,Ownership::unknown,Profile::unknown};}
  }
  fs::path dll(Arch a) const {
    return root_ / (a==Arch::x64?L"x64":L"x86") / (a==Arch::x64?L"HagemiIMEx64.dll":L"HagemiIME.dll");
  }

  static REGSAM view(Arch a) { return a==Arch::x64?KEY_WOW64_64KEY:KEY_WOW64_32KEY; }
  Ownership owner(Arch a) {
    Key shadow;
    const LONG user=RegOpenKeyExW(HKEY_CURRENT_USER,cls_.c_str(),0,KEY_READ|view(a),&shadow.h);
    if (user==ERROR_SUCCESS) return Ownership::foreign;
    if (!missing(user)) return Ownership::unknown;
    Key k;
    const LONG rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,cls_.c_str(),0,KEY_READ|view(a),&k.h);
    if (missing(rc)) return Ownership::absent;
    if (rc!=ERROR_SUCCESS) return Ownership::unknown;
    Key server;
    if (RegOpenKeyExW(k.h,L"InprocServer32",0,KEY_READ|view(a),&server.h)!=ERROR_SUCCESS)
      return Ownership::unknown;
    bool ok=true;
    const auto path=value(server.h,nullptr,ok);
    if (!ok) return Ownership::unknown;
    if (!equal_path(path,dll(a).wstring())) return Ownership::foreign;
    const auto model=value(server.h,L"ThreadingModel",ok);
    return ok&&model==L"Apartment"?Ownership::owned:Ownership::unknown;
  }
  // Ordinary first-run registration proof is deliberately not a Snapshot:
  // it cannot be substituted for the strict privileged observer's result.
  enum class FirstRunRegistration { unknown, registered_no_override, registered_disabled };
  FirstRunRegistration inspect_first_run() noexcept {
    try {
      const auto before=current_user_tip();
      if(before==UserTip::unknown||owner(Arch::x64)!=Ownership::owned||
         owner(Arch::x86)!=Ownership::owned||machine_profile()!=Profile::owned||
         owner(Arch::x64)!=Ownership::owned||owner(Arch::x86)!=Ownership::owned||
         current_user_tip()!=before)return FirstRunRegistration::unknown;
      return before==UserTip::disabled?FirstRunRegistration::registered_disabled:
          FirstRunRegistration::registered_no_override;
    }catch(...){return FirstRunRegistration::unknown;}
  }

  Profile profile() {
    // Privileged registration/unregistration remains strict: ANY product
    // HKCU TIP key halts the transaction, even a legitimate disabled leaf.
    for(auto a:{Arch::x64,Arch::x86}){
      Key shadow;
      const LONG rc=RegOpenKeyExW(HKEY_CURRENT_USER,tip_.c_str(),0,KEY_READ|view(a),&shadow.h);
      if(!missing(rc)){
#ifdef HAGEMI_REGISTRATION_FIXTURE
        if(rc==ERROR_SUCCESS)std::cerr<<"fixture rejected current-user TIP tree in view "<<(a==Arch::x64?"64":"32")<<'\n';
#endif
        return Profile::unknown;
      }
    }
    return machine_profile();
  }

 private:
  enum class UserTip { absent, disabled, unknown };
  static bool exact_value_count(HKEY key,DWORD expected) noexcept {
    DWORD values=0;
    return RegQueryInfoKeyW(key,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
        &values,nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS&&values==expected;
  }
  static bool exactly_disabled(HKEY key) noexcept {
    DWORD data=1,type=0,bytes=sizeof(data);
    return exact_value_count(key,1)&&
      RegQueryValueExW(key,L"Enable",nullptr,&type,reinterpret_cast<BYTE*>(&data),&bytes)==ERROR_SUCCESS&&
      type==REG_DWORD&&bytes==sizeof(data)&&data==0&&exact_value_count(key,1);
  }
  UserTip user_tip_view(Arch a) {
    Key root;
    const LONG rc=RegOpenKeyExW(HKEY_CURRENT_USER,tip_.c_str(),0,KEY_READ|view(a),&root.h);
    if(missing(rc))return UserTip::absent;
    if(rc!=ERROR_SUCCESS||!exact_value_count(root.h,0)||
       !exact_subkeys(root.h,std::array<std::wstring,1>{L"LanguageProfile"}))return UserTip::unknown;
    Key languages;
    if(RegOpenKeyExW(root.h,L"LanguageProfile",0,KEY_READ|view(a),&languages.h)!=ERROR_SUCCESS||
       !exact_value_count(languages.h,0)||
       !exact_subkeys(languages.h,std::array<std::wstring,1>{L"0x00000804"}))return UserTip::unknown;
    Key language;
    const auto profile_id=guid_text(hagemi::identity::kProfile);
    if(RegOpenKeyExW(languages.h,L"0x00000804",0,KEY_READ|view(a),&language.h)!=ERROR_SUCCESS||
       !exact_value_count(language.h,0)||
       !exact_subkeys(language.h,std::array<std::wstring,1>{profile_id}))return UserTip::unknown;
    Key leaf;
    if(RegOpenKeyExW(language.h,profile_id.c_str(),0,KEY_READ|view(a),&leaf.h)!=ERROR_SUCCESS||
       !exact_subkeys(leaf.h,std::array<std::wstring,0>{})||!exactly_disabled(leaf.h))return UserTip::unknown;
    return UserTip::disabled;
  }
  UserTip current_user_tip() {
    const auto a=user_tip_view(Arch::x64),b=user_tip_view(Arch::x86);
    return a==b?a:UserTip::unknown;
  }
  Profile machine_profile() {
    bool present64=false, present86=false;
    for (auto a:{Arch::x64,Arch::x86}) {
      Key k;
      const auto rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,tip_.c_str(),0,KEY_READ|view(a),&k.h);
      if (rc==ERROR_SUCCESS) {
        Key languages;
        const LONG lr=RegOpenKeyExW(k.h,L"LanguageProfile",0,KEY_READ|view(a),&languages.h);
        if (lr!=ERROR_SUCCESS || !exact_subkeys(languages.h,supported_languages))
          return Profile::unknown;
        const std::array<std::wstring,1> expected_profile{guid_text(hagemi::identity::kProfile)};
        for (const auto& language_name:supported_languages) {
          Key language;
          if (RegOpenKeyExW(languages.h,language_name.c_str(),0,KEY_READ|view(a),&language.h)!=ERROR_SUCCESS ||
              !exact_subkeys(language.h,expected_profile)) return Profile::unknown;
          Key profile_key;
          if (RegOpenKeyExW(language.h,expected_profile[0].c_str(),0,KEY_READ|view(a),&profile_key.h)!=ERROR_SUCCESS ||
              !exact_subkeys(profile_key.h,std::array<std::wstring,0>{})) return Profile::unknown;
        }
        (a==Arch::x64 ? present64 : present86)=true;
      }
      else if (!missing(rc)) return Profile::unknown;
    }
    const auto visibility=profile_views(present64,present86);
#ifdef HAGEMI_REGISTRATION_FIXTURE
    std::cerr << "fixture machine TIP visibility 64=" << present64
              << " 32=" << present86 << '\n';
#endif
    if (visibility!=Profile::owned) return visibility;
    const auto& clsid=hagemi::identity::kTextService;
    const auto& profile_id=hagemi::identity::kProfile;
    for (int tries=0; tries<20; ++tries) {
      ITfInputProcessorProfileMgr* mgr=nullptr;
      auto hr=CoCreateInstance(CLSID_TF_InputProcessorProfiles,nullptr,CLSCTX_INPROC_SERVER,
        __uuidof(ITfInputProcessorProfileMgr),reinterpret_cast<void**>(&mgr));
      if (SUCCEEDED(hr)&&mgr) {
        TF_INPUTPROCESSORPROFILE p{};
        hr=mgr->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR,0x0804,clsid,profile_id,nullptr,&p);
        bool match=hr==S_OK&&p.dwProfileType==TF_PROFILETYPE_INPUTPROCESSOR&&p.langid==0x0804&&
            IsEqualGUID(p.clsid,clsid)&&IsEqualGUID(p.guidProfile,profile_id);
        if (!match) {
          IEnumTfInputProcessorProfiles* entries=nullptr;
          if (mgr->EnumProfiles(0,&entries)==S_OK&&entries) {
            for (int i=0;i<4096;++i) {
              ULONG n=0;
              if (entries->Next(1,&p,&n)!=S_OK||n!=1) break;
              if (p.dwProfileType==TF_PROFILETYPE_INPUTPROCESSOR&&p.langid==0x0804&&
                  IsEqualGUID(p.clsid,clsid)&&IsEqualGUID(p.guidProfile,profile_id)) {match=true;break;}
            }
            entries->Release();
          }
        }
        mgr->Release();
        if (match) return Profile::owned;
      }
      Sleep(200);
    }
    return Profile::unknown;
  }

  fs::path root_;
  std::wstring cls_,tip_;
};
} // namespace hagemi::installer_registration_native
#endif
