#pragma once
#ifdef _WIN32
#include "windows_runtime_gate.hpp"
#include <array>
namespace hagemi::runtime_gate {
// An exact authenticated connection, never the legacy auto-reconnecting client.
inline constexpr DWORD runtime_ready_command=WM_APP+17;
inline constexpr DWORD runtime_ready_reply=0x48414752;
inline constexpr DWORD maintenance_ack_reply=0x4841474d;
enum class ControlStatus { absent, busy, denied, timed_out, responded };
struct ControlResult { ControlStatus status; DWORD reply=0; };
namespace control_detail {
inline bool same_medium_user(HANDLE process) noexcept {
  HANDLE a=nullptr,b=nullptr;
  if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&a))return false;
  detail::Handle own(a);
  if(!OpenProcessToken(process,TOKEN_QUERY,&b))return false;
  detail::Handle other(b);
  alignas(void*) std::array<BYTE,512> lhs{},rhs{};
  DWORD n=0,m=0;
  if(!GetTokenInformation(own.value,TokenUser,lhs.data(),static_cast<DWORD>(lhs.size()),&n)||
     !GetTokenInformation(other.value,TokenUser,rhs.data(),static_cast<DWORD>(rhs.size()),&m))return false;
  auto* l=reinterpret_cast<TOKEN_USER*>(lhs.data());
  auto* r=reinterpret_cast<TOKEN_USER*>(rhs.data());
  if(!IsValidSid(l->User.Sid)||!IsValidSid(r->User.Sid)||!EqualSid(l->User.Sid,r->User.Sid))return false;
  TOKEN_ELEVATION e{};
  if(!GetTokenInformation(other.value,TokenElevation,&e,sizeof(e),&n)||n!=sizeof(e)||e.TokenIsElevated)return false;
  if(!GetTokenInformation(other.value,TokenIntegrityLevel,rhs.data(),static_cast<DWORD>(rhs.size()),&m))return false;
  auto* label=reinterpret_cast<TOKEN_MANDATORY_LABEL*>(rhs.data());
  if(!IsValidSid(label->Label.Sid))return false;
  auto count=*GetSidSubAuthorityCount(label->Label.Sid);
  return count&&*GetSidSubAuthority(label->Label.Sid,count-1)==SECURITY_MANDATORY_MEDIUM_RID;
}
inline detail::Handle verify_local_peer(DWORD pid,const detail::Path& expected_image) {
  if(!detail::safe_absolute(expected_image))return detail::Handle(INVALID_HANDLE_VALUE);
  detail::Handle expected(CreateFileW(expected_image.c_str(),FILE_READ_ATTRIBUTES,
    FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  if(!expected.valid()||!detail::canonical_handle(expected.value,expected_image,false))
    return detail::Handle(INVALID_HANDLE_VALUE);

  HANDLE raw=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
  detail::Handle process(raw?raw:INVALID_HANDLE_VALUE);
  DWORD own_session=0,other_session=0,n=32768;
  wchar_t image[32768]{};
  if(!process.valid()||WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT||
     !same_medium_user(process.value)||
     !ProcessIdToSessionId(GetCurrentProcessId(),&own_session)||
     !ProcessIdToSessionId(pid,&other_session)||own_session!=other_session||
     !QueryFullProcessImageNameW(process.value,0,image,&n)||
     !installer_root::detail::equal_name(std::wstring_view(image,n),expected_image.wstring()))
    return detail::Handle(INVALID_HANDLE_VALUE);
  return process;
}
inline detail::Path sibling_image(const wchar_t* name){
  wchar_t exe[32768]{};const auto n=GetModuleFileNameW(nullptr,exe,32768);
  if(!n||n>=32768)return {};
  const detail::Path p(exe);return p.parent_path()/name;
}
struct Transfer {
  OVERLAPPED operation{};
  DWORD message[3]{},reply=0;
  detail::Handle event;
  Transfer():event(INVALID_HANDLE_VALUE){
    HANDLE h=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(h){event=detail::Handle(h);operation.hEvent=h;}
  }
};
}
// Pipe and image are supplied only by fixed product identity and the
// launching module's protected sibling. Three DWORDs match PipeMessage.
inline ControlResult control_request(const std::wstring& pipe_name,
    const detail::Path& expected_image,DWORD expected_pid,DWORD command,
    DWORD timeout_ms) noexcept {
  using detail::Handle;
  try{
    if(!detail::medium_integrity()||pipe_name.empty()||!detail::safe_absolute(expected_image)||
       timeout_ms==0||timeout_ms>5000)return {ControlStatus::denied};
    Handle image_file(CreateFileW(expected_image.c_str(),FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!image_file.valid()||!detail::canonical_handle(image_file.value,expected_image,false))return {ControlStatus::denied};
    Handle connection(CreateFileW(pipe_name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
      FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
    if(!connection.valid()){
      auto e=GetLastError();
      return {e==ERROR_FILE_NOT_FOUND?ControlStatus::absent:
              e==ERROR_PIPE_BUSY?ControlStatus::busy:ControlStatus::denied};
    }
    ULONG pid=0;
    if(!GetNamedPipeServerProcessId(connection.value,&pid)||!pid||(expected_pid&&pid!=expected_pid))
      return {ControlStatus::denied};
    auto process=control_detail::verify_local_peer(pid,expected_image);
    if(!process.valid())return {ControlStatus::denied};
    DWORD mode=PIPE_READMODE_MESSAGE;
    if(!SetNamedPipeHandleState(connection.value,&mode,nullptr,nullptr))return {ControlStatus::denied};
    auto io=std::make_unique<control_detail::Transfer>();
    if(!io->event.valid())return {ControlStatus::denied};
    io->message[0]=command;
    DWORD read=0;
    BOOL done=TransactNamedPipe(connection.value,io->message,sizeof(io->message),
      &io->reply,sizeof(io->reply),&read,&io->operation);
    if(!done){
      if(GetLastError()!=ERROR_IO_PENDING)return {ControlStatus::denied};
      const DWORD ready=WaitForSingleObject(io->event.value,timeout_ms);
      if(ready!=WAIT_OBJECT_0){
        CancelIoEx(connection.value,&io->operation);
        // Keep buffers alive if cancellation itself cannot settle. This is
        // a terminal abnormal path in the short-lived deployer process.
        if(WaitForSingleObject(io->event.value,1000)!=WAIT_OBJECT_0)(void)io.release();
        return {ControlStatus::timed_out};
      }
      if(!GetOverlappedResult(connection.value,&io->operation,&read,FALSE))
        return {ControlStatus::denied};
    }
    if(read!=sizeof(DWORD)||WaitForSingleObject(process.value,0)!=WAIT_TIMEOUT)
      return {ControlStatus::denied};
    return {ControlStatus::responded,io->reply};
  }catch(...){return {ControlStatus::denied};}
}
} // namespace hagemi::runtime_gate
#endif
