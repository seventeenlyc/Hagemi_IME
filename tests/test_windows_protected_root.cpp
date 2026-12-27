#include "../src/installer_root/windows_protected_root.hpp"
#include <sddl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>

using hagemi::installer_root::ProtectedRoot;
namespace fs=std::filesystem;
namespace {
void require(bool condition,const char* what) {
  if(!condition) throw std::runtime_error(what);
}
struct Descriptor {
  PSECURITY_DESCRIPTOR sd=nullptr;
  SECURITY_ATTRIBUTES sa{};
  explicit Descriptor(const std::wstring& sddl) {
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&sd,nullptr)!=FALSE,
            "fixture SDDL parse failed");
    sa={static_cast<DWORD>(sizeof(sa)),sd,FALSE};
  }
  ~Descriptor(){if(sd) LocalFree(sd);}
  Descriptor(const Descriptor&)=delete;
};
constexpr const wchar_t* strict=L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)";
constexpr const wchar_t* loose=L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GW;;;BU)";
constexpr const wchar_t* inherit_only_loose=L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICIIO;GW;;;BU)";
constexpr const wchar_t* unprotected=L"O:BAD:(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)";
constexpr const wchar_t* strict_file=L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)";
constexpr const wchar_t* loose_file=L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GW;;;BU)";

std::wstring env(const wchar_t* key) {
  const auto n=GetEnvironmentVariableW(key,nullptr,0);
  require(n>1&&n<32768,"required isolated runner environment missing");
  std::wstring value(n,L'\0');
  const auto got=GetEnvironmentVariableW(key,value.data(),n);
  require(got>0&&got<n,"environment value changed");
  value.resize(got);return value;
}
void create_dir(const fs::path& path,const std::wstring& sddl) {
  Descriptor desc(sddl);
  if(!CreateDirectoryW(path.c_str(),&desc.sa))
    throw std::system_error(static_cast<int>(GetLastError()),std::system_category(),"isolated directory creation");
}
// CreateDirectory can protect a caller-supplied descriptor even without an
// SDDL P flag. Explicitly apply UNPROTECTED_DACL_SECURITY_INFORMATION and
// read back the actual control bits so the negative fixture is not assumed.
void set_unprotected_and_verify(const fs::path& path) {
  Descriptor desc(unprotected);
  BOOL present=FALSE, defaulted=FALSE;
  PACL dacl=nullptr;
  require(GetSecurityDescriptorDacl(desc.sd,&present,&dacl,&defaulted)&&present&&dacl,
          "fixture explicit DACL missing");
  hagemi::installer_root::detail::Handle h(CreateFileW(path.c_str(),READ_CONTROL|WRITE_DAC,
      FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  require(h.valid(),"fixture DACL handle failed");
  require(SetSecurityInfo(h.value,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION|UNPROTECTED_DACL_SECURITY_INFORMATION,
                          nullptr,nullptr,dacl,nullptr)==ERROR_SUCCESS,"unprotect fixture DACL failed");
  hagemi::installer_root::detail::SecurityMemory actual;
  PACL readback=nullptr;
  require(GetSecurityInfo(h.value,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&readback,nullptr,
                          &actual.value)==ERROR_SUCCESS&&actual.value&&readback,"fixture DACL readback failed");
  SECURITY_DESCRIPTOR_CONTROL control{};
  DWORD revision=0;
  require(GetSecurityDescriptorControl(actual.value,&control,&revision)&&!(control&SE_DACL_PROTECTED),
          "fixture DACL is still protected");
}
void create_file(const fs::path& path,const wchar_t* sddl) {
  Descriptor desc(sddl);
  hagemi::installer_root::detail::Handle handle(CreateFileW(path.c_str(),GENERIC_WRITE,0,&desc.sa,CREATE_NEW,
                                                           FILE_ATTRIBUTE_NORMAL,nullptr));
  require(handle.valid(),"fixture file creation failed");
  const char value[]="payload sentinel";
  DWORD written=0;
  require(WriteFile(handle.value,value,static_cast<DWORD>(sizeof(value)-1),&written,nullptr)&&written==sizeof(value)-1,
          "fixture file write failed");
}
std::wstring token_user_sddl() {
  HANDLE raw=INVALID_HANDLE_VALUE;
  require(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw)!=FALSE,"fixture token query failed");
  hagemi::installer_root::detail::Handle handle(raw);
  DWORD n=0;
  GetTokenInformation(handle.value,TokenUser,nullptr,0,&n);
  require(n>0&&n<65536,"fixture user SID length invalid");
  std::vector<BYTE> buffer(n);
  require(GetTokenInformation(handle.value,TokenUser,buffer.data(),n,&n)!=FALSE,"fixture token user unavailable");
  auto* token=reinterpret_cast<TOKEN_USER*>(buffer.data());
  LPWSTR sid=nullptr;
  require(ConvertSidToStringSidW(token->User.Sid,&sid)!=FALSE,"fixture SID format failed");
  std::wstring value=L"O:"+std::wstring(sid)+L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GRGX;;;BU)";
  LocalFree(sid);return value;
}
}
int main() {
  fs::path workspace;
  try {
    require(env(L"GITHUB_ACTIONS")==L"true"&&env(L"RUNNER_OS")==L"Windows","only hosted Windows fixture allowed");
    const fs::path temp(env(L"RUNNER_TEMP"));
    workspace=temp/(L"hagemi-protected-root-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    require(CreateDirectoryW(workspace.c_str(),nullptr)!=FALSE,"fresh isolated workspace failed");
    const auto root=workspace/L"product", payload=root/L"worker.exe";
    create_dir(root,strict);
    create_file(payload,strict_file);
    {
      auto guard=ProtectedRoot::open(root);
      require(guard.has_value(),"protected root refused");
      const auto file=guard->hold_payload(L"worker.exe");
      require(file.has_value(),"protected payload refused");
      char data[32]{};DWORD n=0;
      require(ReadFile(*file,data,static_cast<DWORD>(sizeof(data)),&n,nullptr)!=FALSE&&
              std::string(data,n)=="payload sentinel","borrowed handle read failed");
      const auto rw=CreateFileW(payload.c_str(),GENERIC_WRITE,
                    FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
      if(rw!=INVALID_HANDLE_VALUE) CloseHandle(rw);
      require(rw==INVALID_HANDLE_VALUE,"held payload accepted a writer");
      require(!MoveFileExW(payload.c_str(),(root/L"moved.exe").c_str(),0),"held payload was renamed");
      require(!MoveFileExW(root.c_str(),(workspace/L"moved-product").c_str(),0),"held root was renamed");
      for(const wchar_t* bad:{L"../worker.exe",L"worker.exe.",L"worker.exe:stream",L"CON.txt",L"C:\\Windows\\not-a-payload"})
        require(!guard->hold_payload(bad),"unsafe relative path accepted");
    }
    create_dir(workspace/L"loose",loose);
    require(!ProtectedRoot::open(workspace/L"loose"),"untrusted root writer accepted");
    create_dir(workspace/L"inherit-only",inherit_only_loose);
    require(!ProtectedRoot::open(workspace/L"inherit-only"),"untrusted inheritable writer accepted");
    create_dir(workspace/L"null-dacl",L"O:BAD:NO_ACCESS_CONTROL");
    require(!ProtectedRoot::open(workspace/L"null-dacl"),"null DACL accepted");
    create_dir(workspace/L"unprotected",strict);
    set_unprotected_and_verify(workspace/L"unprotected");
    require(!ProtectedRoot::open(workspace/L"unprotected"),"unprotected root DACL accepted");
    create_dir(workspace/L"user-owner",token_user_sddl());
    require(!ProtectedRoot::open(workspace/L"user-owner"),"ordinary user owner accepted");
    create_dir(root/L"nested",strict);
    create_file(root/L"nested"/L"payload.dll",strict_file);
    create_dir(root/L"loose-dir",loose);
    create_file(root/L"loose-dir"/L"payload.dll",strict_file);
    create_file(root/L"loose.exe",loose_file);
    {
      auto guard=ProtectedRoot::open(root);
      require(guard.has_value()&&!guard->hold_payload(L"loose.exe"),"untrusted payload writer accepted");
      require(guard->hold_payload(L"nested\\payload.dll").has_value(),"nested protected payload refused");
      require(!guard->hold_payload(L"loose-dir\\payload.dll"),"untrusted intermediate directory accepted");
    }
    const auto alias=root/L"alias.exe";
    require(CreateHardLinkW(alias.c_str(),payload.c_str(),nullptr)!=FALSE,"hardlink fixture creation failed");
    {
      auto guard=ProtectedRoot::open(root);
      require(guard.has_value()&&!guard->hold_payload(L"worker.exe")&&!guard->hold_payload(L"alias.exe"),
              "hardlinked payload accepted");
    }
    require(DeleteFileW(alias.c_str())!=FALSE,"fixture hardlink cleanup failed");
    const fs::path junction(env(L"HAGEMI_PROTECTED_ROOT_JUNCTION"));
    require(!ProtectedRoot::open(junction/L"child"),"junction ancestor accepted");
    std::ifstream verify(payload,std::ios::binary);
    const std::string content((std::istreambuf_iterator<char>(verify)),std::istreambuf_iterator<char>());
    require(content=="payload sentinel","payload sentinel changed");
    verify.close();
    fs::remove_all(workspace);
    std::cout<<"protected-root actual Windows owner/ACL, handle, hardlink, lexical and junction checks PASS\n";
    return 0;
  } catch(const std::exception& e) {
    std::error_code ignored;
    if(!workspace.empty()) fs::remove_all(workspace,ignored);
    std::cerr<<e.what()<<'\n';
    return 1;
  }
}

