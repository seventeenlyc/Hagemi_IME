// Hosted-only evidence probe. The actual installed launcher and service are
// not replaced by this test. No mutation, no process termination.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <iostream>
#include <string_view>
#include "../HagemiRegistrationObserver.hpp"
#include "../first_run/ordinary_runtime.hpp"
#include "installer_session/windows_runtime_ready_guard.hpp"
#include "installer_generation/curated_profile.hpp"
#ifndef HAGEMI_HOSTED_FIRST_RUN_CLOSURE
#error Hosted fixture only
#endif
namespace session=hagemi::installer_session;
namespace reg=hagemi::installer_registration_native;
namespace gate=hagemi::runtime_gate;
namespace fs=std::filesystem;
using first_run::Handle;
constexpr std::string_view expected=HAGEMI_CANDIDATE_DIGEST;

// Read the PID and readiness reply from one authenticated connection.
// Do not open/close a throwaway pipe first: the single-instance legacy
// server may still be completing the disconnected request.
std::optional<DWORD> ready_pid(const std::wstring& pipe,const fs::path& image){
  namespace control=gate::control_detail;
  auto image_file=Handle(CreateFileW(image.c_str(),FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  if(!image_file.valid()||!first_run::canonical_handle(image_file.value,image,false))return std::nullopt;
  auto connection=Handle(CreateFileW(pipe.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
      FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
  if(!connection.valid())return std::nullopt;
  ULONG pid=0;
  if(!GetNamedPipeServerProcessId(connection.value,&pid)||!pid)return std::nullopt;
  auto process=control::verify_local_peer(pid,image);
  if(!process.valid())return std::nullopt;
  DWORD mode=PIPE_READMODE_MESSAGE;
  if(!SetNamedPipeHandleState(connection.value,&mode,nullptr,nullptr))return std::nullopt;
  auto io=std::make_unique<control::Transfer>();
  if(!io->event.valid())return std::nullopt;
  io->message[0]=gate::runtime_ready_command;
  DWORD read=0;
  if(!TransactNamedPipe(connection.value,io->message,sizeof(io->message),
      &io->reply,sizeof(io->reply),&read,&io->operation)){
    if(GetLastError()!=ERROR_IO_PENDING)return std::nullopt;
    if(WaitForSingleObject(io->event.value,1000)!=WAIT_OBJECT_0){
      CancelIoEx(connection.value,&io->operation);
      if(WaitForSingleObject(io->event.value,1000)!=WAIT_OBJECT_0)(void)io.release();
      return std::nullopt;
    }
    if(!GetOverlappedResult(connection.value,&io->operation,&read,FALSE))return std::nullopt;
  }
  if(read!=sizeof(DWORD)||io->reply!=gate::runtime_ready_reply||
      WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT)return std::nullopt;
  return pid;
}

int wmain(int argc,wchar_t** argv){
  if(argc!=2||!session::runtime_guard_detail::ordinary_medium()||
     !session::program_files_detail::native_amd64())return 2;
  const std::wstring_view verb(argv[1]);
  if(verb!=L"--absent"&&verb!=L"--present"&&verb!=L"--ready"&&verb!=L"--diagnose")return 2;
  auto parent=session::ProgramFilesParent::open();if(!parent)return 3;
  const auto marker=parent->path()/L"HagemiIME"/L"runtime-ready.v1";
  auto proof=session::WindowsRuntimeReadyGuard::open();
  if(verb==L"--absent"){
    if(proof)return 10;
    DWORD a=GetFileAttributesW(marker.c_str()),e=GetLastError();
    return a==INVALID_FILE_ATTRIBUTES&&(e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND)?0:10;
  }
  if(!proof)return 11;
  const auto* active=proof->generation().held_root_path();
  const auto* digest=proof->generation().held_manifest_digest();
  if(!active||!digest||*digest!=expected)return 12;
#ifdef HAGEMI_CURATED_FIRST_RUN
  if(!hagemi::installer_generation::curated_profile::exact_dictionary(proof->generation().manifest().files))return 12;
#else
  if(proof->generation().manifest().files.size()!=91)return 12;
#endif
  if(FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)))return 13;
  struct Uninit{~Uninit(){CoUninitialize();}} uninit;
  reg::WindowsRegistrationObserver observer(*active);
  if(observer.inspect_first_run()==reg::WindowsRegistrationObserver::FirstRunRegistration::unknown)return 14;
  if(verb==L"--present")return 0;
  if(verb==L"--diagnose"){
    auto tree=first_run::user_tree(false);
    if(!tree){std::cout<<"tree=0\n";return 21;}
    const bool safe=first_run::profile_tree_safe(tree->rime);
    const bool config=first_run::configs_present(*tree);
    const bool build=first_run::build_present(*tree);
    const bool no_other=first_run::no_other_runtime(*active);
    const auto pipe=first_run::pipe_name();
    const bool absent=pipe&&first_run::pipe_state(*pipe,0,*active/L"x64"/L"WeaselServer.exe")==first_run::Pipe::absent;
    std::cout<<"tree=1; safe="<<safe<<"; config="<<config<<"; build="<<build
             <<"; no_other="<<no_other<<"; pipe_absent="<<absent<<"\n";
    // Only the ordinary test child can run a separate, bounded diagnostic
    // deploy when the failed launch left safe configs and no active service.
    return safe&&config&&no_other&&absent?0:21;
  }
  auto t=first_run::user_tree(false);
  if(!t||!first_run::configs_present(*t)||!first_run::build_present(*t))return 15;
  auto name=first_run::pipe_name();if(!name)return 16;
  auto image=*active/L"x64"/L"WeaselServer.exe";
  auto pid=ready_pid(*name,image);if(!pid)return 17;
  // Gate conflict must be real, not a process-name heuristic. No maintenance
  // message is sent by the probe; acquiring would mean the service is wrong.
  auto g=gate::Gate::open_current_user();if(!g)return 18;
  if(g->begin_maintenance_admission()!=gate::Result::acquired)return 19;
  if(g->try_maintenance_resource()!=gate::Result::busy)return 19;
  if(!g->release())return 19;
  const auto after=ready_pid(*name,image);if(!after||*after!=*pid)return 20;
  std::cout<<*pid<<'\n';
  return 0;
}
