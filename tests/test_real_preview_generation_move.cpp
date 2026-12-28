#include "../src/installer_generation/windows_generation_slots.hpp"
#include <sddl.h>
#include <array>
#include <algorithm>
#include <iostream>
#include <stdexcept>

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
std::string read_manifest(const fs::path& p){
  std::uint64_t n=0;auto h=source_handle(p,n);require(n<=kMaxManifestBytes,"manifest bound");
  std::string bytes(static_cast<size_t>(n),'\0');size_t offset=0;
  while(offset<bytes.size()){
    DWORD got=0;const auto want=static_cast<DWORD>(bytes.size()-offset);
    require(ReadFile(h.value,bytes.data()+offset,want,&got,nullptr)&&got&&got<=want,"manifest read");
    offset+=got;
  }
  require_eof(h.value);return bytes;
}
void copy_member(const fs::path& source,const fs::path& target,std::uint64_t expected){
  std::uint64_t bytes=0;auto in=source_handle(source,bytes);require(bytes==expected,"source size mismatch");
  auto out=new_file(target);
  std::array<char,65536> buffer{};
  while(bytes){
    const auto want=static_cast<DWORD>((std::min)(bytes,static_cast<std::uint64_t>(buffer.size())));
    DWORD got=0;require(ReadFile(in.value,buffer.data(),want,&got,nullptr)&&got&&got<=want,"source copy read");
    write_bytes(out.value,buffer.data(),got);bytes-=got;
  }
  require_eof(in.value);require(FlushFileBuffers(out.value)!=FALSE,"protected copy flush");
}
void mirror_verified_stage(const fs::path& stage,const fs::path& destination){
  using namespace win_detail;
  const auto attrs=GetFileAttributesW(stage.c_str());
  require(attrs!=INVALID_FILE_ATTRIBUTES&&(attrs&FILE_ATTRIBUTE_DIRECTORY)&&!(attrs&FILE_ATTRIBUTE_REPARSE_POINT),
          "source staging directory");
  auto root_handle=Handle(CreateFileW(stage.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
  require(root_handle.valid()&&hagemi::installer_root::detail::canonical_handle(root_handle.value,stage,true),
          "source staging path identity");
  const auto bytes=read_manifest(stage/native_path(kManifestName));
  hagemi::installer_payload::Digest digest{};
  require(hagemi::installer_payload::detail::parse(kExpectedDigest,digest),"fixed expected digest");
  const auto manifest=authenticated_manifest(bytes,digest);
  require(manifest&&manifest->files.size()==85&&enumerate(stage,*manifest),"source inventory and manifest");
  protected_dir(destination);
  for(const auto& item:manifest->members)
    if(item.second.directory)protected_dir(destination/native_path(item.second.path));
  {
    auto h=new_file(destination/native_path(kManifestName));
    write_bytes(h.value,bytes.data(),static_cast<DWORD>(bytes.size()));
    require(FlushFileBuffers(h.value)!=FALSE,"manifest mirror flush");
  }
  for(const auto& member:manifest->files)
    copy_member(stage/native_path(member.path),destination/native_path(member.path),member.bytes);
}
void checked_image(const fs::path& p){
  auto proof=VerifiedGeneration::open(p,kExpectedDigest);
  require(proof&&proof->manifest().files.size()==85,"complete native verified generation");
}
void absent_path(const fs::path& p){
  const auto attributes=GetFileAttributesW(p.c_str());
  require(attributes==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND,"expected absent slot");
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
  // The real payload is never executed; the observer is explicitly synthetic.
  WindowsRecordStore store(root,StoreSecurity::protected_product);
  Record initial{Operation::fresh,Direction::forward,Phase::ready,0,std::string(32,'9'),"-",std::string(kExpectedDigest)};
  persist(store,std::nullopt,initial);
  auto pending=intent(initial,*expected(initial.operation,0));require(pending.has_value(),"publish intent");
  persist(store,initial,*pending);
  const auto attempt=[&](const Record& record){
    return apply_generation_move(*lease,record,"-",kExpectedDigest,fixture_absent_registration);
  };
  require(apply_generation_move(*lease,*pending,"-",std::string(64,'f'),fixture_absent_registration)==MoveOutcome::refused,
          "wrong external digest authorized move");
  absent_path(root/L"active");
  require(attempt(*pending)==MoveOutcome::moved,"real preview publish");
  checked_image(root/L"active");absent_path(root/L"staged");
  require(attempt(*pending)==MoveOutcome::refused,"forward intent replay");
  auto forward_done=complete(*pending,*expected(initial.operation,1));require(forward_done.has_value(),"publish completion");
  persist(store,*pending,*forward_done);
  auto rollback=start_rollback(*forward_done,*expected(initial.operation,1));require(rollback.has_value(),"explicit rollback");
  persist(store,*forward_done,*rollback);
  auto reverse_intent=intent(*rollback,*expected(initial.operation,1));require(reverse_intent.has_value(),"rollback intent");
  persist(store,*rollback,*reverse_intent);
  require(attempt(*reverse_intent)==MoveOutcome::moved,"real preview reverse publish");
  checked_image(root/L"staged");absent_path(root/L"active");
  require(attempt(*reverse_intent)==MoveOutcome::refused,"reverse intent replay");
  auto reverse_done=complete(*reverse_intent,*expected(initial.operation,0));require(reverse_done.has_value(),"rollback completion");
  persist(store,*reverse_intent,*reverse_done);
  auto terminal=finish(*reverse_done,*expected(initial.operation,0));require(terminal.has_value(),"rollback terminal");
  persist(store,*reverse_done,*terminal);
  // Retain staging until the isolated fixture is disposed; this is not a
  // production terminal cleanup implementation.
  checked_image(root/L"staged");
  std::cout<<"Actual preview 85/85 native verified; independent digest "<<kExpectedDigest
           <<"; lease-held forward/reverse physical directory transition, durable readback and replay refusal PASS (synthetic registration)\n";
}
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
    run(owned/L"HagemiIME",runner/L"hagemi-047-staging");
    require(fs::remove_all(owned)>0,"owned fixture cleanup");owned.clear();
    return 0;
  }catch(const std::exception& e){
    if(!owned.empty()){std::error_code ignored;fs::remove_all(owned,ignored);}
    std::cerr<<e.what()<<'\n';return 1;
  }
}
