#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include "../installer_root/windows_protected_root.hpp"
#include <filesystem>
#include <limits>
#include <utility>
#include "install_journal.hpp"

namespace hagemi::install_journal {
enum class ReadState { absent, valid_record, blocked };
enum class WriteState { applied, refused, ambiguous };
enum class StoreSecurity { caller_owned_fixture, protected_product };
struct ReadResult {
  ReadState state;
  std::optional<Record> record;
};
inline bool same_record(const Record& a,const Record& b) {
  const auto x=encode(a),y=encode(b);return x&&y&&x==y;
}
// For an existing exclusively owned local directory only. This class is
// not an elevated installer entry point. Production must additionally prove
// root ACL/ownership and hold the product-wide transaction lock. The
// protected_product mode additionally validates the root and record security
// and gives each temporary record an explicit protected ACL. It still MUST
// be used with an independently authenticated root and exclusive lease. It never
// creates, removes, repairs or follows an arbitrary path, and leaves a
// stranded temporary record for explicit recovery instead of deleting it.
class WindowsRecordStore {
 public:
  explicit WindowsRecordStore(std::filesystem::path root, StoreSecurity security=StoreSecurity::caller_owned_fixture)
      :root_(std::move(root)),security_(security) {}
  ReadResult read() const noexcept {
    try {
      const auto root_id=inspect_root();
      if (!root_id||!temp_absent()) return blocked();
      const auto result=read_record();
      return inspect_root()==root_id?result:blocked();
    } catch (...) { return blocked(); }
  }
  WriteState write(const std::optional<Record>& expected_current,const Record& next) const noexcept {
    try {
      const auto root_id=inspect_root();
      if(!root_id) return WriteState::refused;
      const auto initial=read();
      if (!matches(initial,expected_current)||!legal_successor(expected_current,next)) return WriteState::refused;
      const auto bytes=encode(next);
      if (!bytes||inspect_root()!=root_id) return WriteState::refused;
      const auto tmp=temp(),dest=record_path();
      hagemi::installer_root::detail::SecurityMemory descriptor;
      SECURITY_ATTRIBUTES security_attributes{};
      if(security_==StoreSecurity::protected_product){
        if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)",SDDL_REVISION_1,&descriptor.value,nullptr))return WriteState::refused;
        security_attributes={static_cast<DWORD>(sizeof(security_attributes)),descriptor.value,FALSE};
      }
      const auto raw=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,
                                  descriptor.value?&security_attributes:nullptr,CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr);
      const auto create_error=raw==INVALID_HANDLE_VALUE?GetLastError():ERROR_SUCCESS;
      Handle h(raw);
      if (!h.valid()) return create_error==ERROR_FILE_EXISTS||create_error==ERROR_ALREADY_EXISTS
        ?WriteState::refused:WriteState::ambiguous;
      DWORD written=0;
      if (!WriteFile(h.get(),bytes->data(),static_cast<DWORD>(bytes->size()),&written,nullptr)||
          written!=bytes->size()||!FlushFileBuffers(h.get())) return WriteState::ambiguous;
      if (!h.close_checked()) return WriteState::ambiguous;
      // Recheck the prior record without consulting the temp file we just
      // created. A concurrent or untrusted writer violates our caller contract;
      // never overwrite an unexpectedly changed record.
      if (inspect_root()!=root_id||!matches(read_record(),expected_current)||!matches(read_path(tmp),next)||
          inspect_root()!=root_id)
        return WriteState::ambiguous;
      DWORD flags=MOVEFILE_WRITE_THROUGH;
      if (expected_current) flags|=MOVEFILE_REPLACE_EXISTING;
      if (!MoveFileExW(tmp.c_str(),dest.c_str(),flags)) return WriteState::ambiguous;
      const auto actual=read();
      return inspect_root()==root_id&&actual.state==ReadState::valid_record&&actual.record&&same_record(*actual.record,next)
          ?WriteState::applied:WriteState::ambiguous;
    } catch (...) { return WriteState::ambiguous; }
  }
 private:
  using Path=std::filesystem::path;
  Path root_;
  StoreSecurity security_;
  struct Handle {
    HANDLE h;
    explicit Handle(HANDLE value):h(value){}
    ~Handle(){close();}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
    [[nodiscard]] bool valid() const noexcept { return h!=INVALID_HANDLE_VALUE; }
    [[nodiscard]] HANDLE get() const noexcept { return h; }
    bool close_checked() noexcept { if(!valid()) return true;const auto ok=CloseHandle(h);h=INVALID_HANDLE_VALUE;return ok!=FALSE; }
    void close() noexcept { (void)close_checked(); }
  };
  static ReadResult blocked() noexcept { return {ReadState::blocked,std::nullopt}; }
  Path temp() const { return root_/L"journal.v1.tmp"; }
  Path record_path() const { return root_/L"journal.v1"; }
  struct DirectoryId {
    DWORD volume, high, low;
    bool operator==(const DirectoryId& b) const noexcept {
      return volume==b.volume&&high==b.high&&low==b.low;
    }
    bool operator!=(const DirectoryId& b) const noexcept {return !(*this==b);}
  };
  static bool equal_name(const std::wstring& a,const std::wstring& b) noexcept {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
  }
  static bool safe_component(const std::wstring& name) {
    if(name.empty()||name.size()>255||name.front()==L' '||
       name.back()==L' '||name.back()==L'.') return false;
    for(wchar_t c:name) if(c<32||std::wstring_view(L"<>:\"/\\|?*").find(c)!=std::wstring_view::npos) return false;
    auto stem=name.substr(0,name.find(L'.'));
    while(!stem.empty()&&stem.back()==L' ') stem.pop_back();
    for(const wchar_t* reserved:{L"CON",L"PRN",L"AUX",L"NUL",L"CONIN$",L"CONOUT$"})
      if(equal_name(stem,reserved)) return false;
    if(stem.size()==4&&(equal_name(stem.substr(0,3),L"COM")||equal_name(stem.substr(0,3),L"LPT"))) {
      const auto c=stem[3];
      if((c>=L'0'&&c<=L'9')||c==L'\u00b9'||c==L'\u00b2'||c==L'\u00b3') return false;
    }
    return true;
  }
  std::optional<DirectoryId> inspect_root() const {
    const auto drive=root_.root_name().wstring();
    if (!root_.is_absolute()||!root_.has_relative_path()||drive.size()!=2||
        !((drive[0]>=L'A'&&drive[0]<=L'Z')||(drive[0]>=L'a'&&drive[0]<=L'z'))||drive[1]!=L':'||
        root_.wstring().find(L'/')!=std::wstring::npos) return std::nullopt;
    // Reject all ambiguous Win32 lexical components before touching any path.
    for(const auto& part:root_.relative_path()) if(!safe_component(part.wstring())) return std::nullopt;
    if(GetDriveTypeW(root_.root_path().c_str())!=DRIVE_FIXED) return std::nullopt;
    auto current=root_.root_path();
    std::optional<DirectoryId> result;
    for(const auto& part:root_.relative_path()) {
      current/=part;
      const bool secure_final=security_==StoreSecurity::protected_product&&current==root_;
      Handle h(CreateFileW(current.c_str(),FILE_READ_ATTRIBUTES|(secure_final?READ_CONTROL:0u),
          FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
          FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
      BY_HANDLE_FILE_INFORMATION info{};
      if(!h.valid()||!GetFileInformationByHandle(h.get(),&info)||
         (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||
         !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
         (secure_final&&!hagemi::installer_root::detail::protected_security(h.get(),true))) return std::nullopt;
      std::array<wchar_t,32768> final{};
      const auto n=GetFinalPathNameByHandleW(h.get(),final.data(),static_cast<DWORD>(final.size()),
                                            FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
      if(!n||n>=final.size()||
         !equal_name(std::wstring(final.data(),n),L"\\\\?\\"+current.wstring())) return std::nullopt;
      result=DirectoryId{info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow};
    }
    return result;
  }
  bool temp_absent() const {
    const auto path=temp();
    const auto attrs=GetFileAttributesW(path.c_str());
    const auto error=attrs==INVALID_FILE_ATTRIBUTES?GetLastError():ERROR_SUCCESS;
    return attrs==INVALID_FILE_ATTRIBUTES&&error==ERROR_FILE_NOT_FOUND;
  }
  ReadResult read_record() const { return read_path(record_path()); }
  ReadResult read_path(const Path& path) const {
    const auto root_id=inspect_root();
    if(!root_id) return blocked();
    const auto raw=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                               OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    const auto error=raw==INVALID_HANDLE_VALUE?GetLastError():ERROR_SUCCESS;
    Handle h(raw);
    if(!h.valid()) return error==ERROR_FILE_NOT_FOUND&&inspect_root()==root_id?
      ReadResult{ReadState::absent,std::nullopt}:blocked();
    BY_HANDLE_FILE_INFORMATION info{};
    if(GetFileType(h.get())!=FILE_TYPE_DISK||!GetFileInformationByHandle(h.get(),&info)||
       (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
       info.nNumberOfLinks!=1||info.nFileSizeHigh!=0||!info.nFileSizeLow||info.nFileSizeLow>256) return blocked();
    if(security_==StoreSecurity::protected_product&&
       (!hagemi::installer_root::detail::canonical_handle(h.get(),path,false)||
        !hagemi::installer_root::detail::protected_security(h.get(),true)))return blocked();
    std::array<char,257> bytes{};
    DWORD got=0;
    if(!ReadFile(h.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&got,nullptr)||got!=info.nFileSizeLow) return blocked();
    auto parsed=decode(std::string_view(bytes.data(),got));
    if(!parsed||inspect_root()!=root_id) return blocked();
    return {ReadState::valid_record,std::move(parsed)};
  }
  static bool matches(const ReadResult& current,const std::optional<Record>& expected) {
    if(!expected) return current.state==ReadState::absent;
    return current.state==ReadState::valid_record&&current.record&&same_record(*current.record,*expected);
  }
};
} // namespace hagemi::install_journal
#endif
