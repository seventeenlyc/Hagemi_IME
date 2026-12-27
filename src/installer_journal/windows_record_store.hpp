#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <limits>
#include <utility>
#include "install_journal.hpp"

namespace hagemi::install_journal {
enum class ReadState { absent, valid_record, blocked };
enum class WriteState { applied, refused, ambiguous };
struct ReadResult {
  ReadState state;
  std::optional<Record> record;
};
inline bool same_record(const Record& a,const Record& b) {
  const auto x=encode(a),y=encode(b);return x&&y&&x==y;
}
// For an existing exclusively owned local directory only. This class is
// not an elevated installer entry point. Production must additionally prove
// root ACL/ownership and hold the product-wide transaction lock. It never
// creates, removes, repairs or follows an arbitrary path, and leaves a
// stranded temporary record for explicit recovery instead of deleting it.
class WindowsRecordStore {
 public:
  explicit WindowsRecordStore(std::filesystem::path root) : root_(std::move(root)) {}
  ReadResult read() const noexcept {
    try {
      if (!safe_root()||!temp_absent()) return blocked();
      return read_record();
    } catch (...) { return blocked(); }
  }
  WriteState write(const std::optional<Record>& expected_current,const Record& next) const noexcept {
    try {
      const auto initial=read();
      if (!matches(initial,expected_current)||!legal_successor(expected_current,next)) return WriteState::refused;
      const auto bytes=encode(next);
      if (!bytes||!safe_root()) return WriteState::refused;
      const auto tmp=temp(),dest=record_path();
      Handle h(CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
      if (!h.valid()) return GetLastError()==ERROR_FILE_EXISTS||GetLastError()==ERROR_ALREADY_EXISTS
        ?WriteState::refused:WriteState::ambiguous;
      DWORD written=0;
      if (!WriteFile(h.get(),bytes->data(),static_cast<DWORD>(bytes->size()),&written,nullptr)||
          written!=bytes->size()||!FlushFileBuffers(h.get())) return WriteState::ambiguous;
      if (!h.close_checked()) return WriteState::ambiguous;
      // Recheck the prior record without consulting the temp file we just
      // created. A concurrent or untrusted writer violates our caller contract;
      // never overwrite an unexpectedly changed record.
      if (!safe_root()||!matches(read_record(),expected_current)||!matches(read_path(tmp),next))
        return WriteState::ambiguous;
      DWORD flags=MOVEFILE_WRITE_THROUGH;
      if (expected_current) flags|=MOVEFILE_REPLACE_EXISTING;
      if (!MoveFileExW(tmp.c_str(),dest.c_str(),flags)) return WriteState::ambiguous;
      const auto actual=read();
      return actual.state==ReadState::valid_record&&actual.record&&same_record(*actual.record,next)
          ?WriteState::applied:WriteState::ambiguous;
    } catch (...) { return WriteState::ambiguous; }
  }
 private:
  using Path=std::filesystem::path;
  Path root_;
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
  bool safe_root() const {
    const auto drive=root_.root_name().wstring();
    if (!root_.is_absolute()||!root_.has_relative_path()||drive.size()!=2||
        !((drive[0]>=L'A'&&drive[0]<=L'Z')||(drive[0]>=L'a'&&drive[0]<=L'z'))||drive[1]!=L':' ||
        GetDriveTypeW(root_.root_path().c_str())!=DRIVE_FIXED) return false;
    auto current=root_.root_path();
    for(const auto& part:root_.relative_path()) {
      if(part.empty()||part==L"."||part==L"..") return false;
      current/=part;
      const auto attr=GetFileAttributesW(current.c_str());
      if(attr==INVALID_FILE_ATTRIBUTES||(attr&FILE_ATTRIBUTE_REPARSE_POINT)||
         !(attr&FILE_ATTRIBUTE_DIRECTORY)) return false;
    }
    return true;
  }
  bool temp_absent() const {
    const auto attrs=GetFileAttributesW(temp().c_str());
    return attrs==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
  }
  ReadResult read_record() const { return read_path(record_path()); }
  ReadResult read_path(const Path& path) const {
    if(!safe_root()) return blocked();
    Handle h(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                          OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!h.valid()) return GetLastError()==ERROR_FILE_NOT_FOUND?
      ReadResult{ReadState::absent,std::nullopt}:blocked();
    BY_HANDLE_FILE_INFORMATION info{};
    if(GetFileType(h.get())!=FILE_TYPE_DISK||!GetFileInformationByHandle(h.get(),&info)||
       (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
       info.nNumberOfLinks!=1||info.nFileSizeHigh!=0||!info.nFileSizeLow||info.nFileSizeLow>256) return blocked();
    std::array<char,257> bytes{};
    DWORD got=0;
    if(!ReadFile(h.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&got,nullptr)||got!=info.nFileSizeLow) return blocked();
    auto parsed=decode(std::string_view(bytes.data(),got));
    if(!parsed) return blocked();
    return {ReadState::valid_record,std::move(parsed)};
  }
  static bool matches(const ReadResult& current,const std::optional<Record>& expected) {
    if(!expected) return current.state==ReadState::absent;
    return current.state==ReadState::valid_record&&current.record&&same_record(*current.record,*expected);
  }
};
} // namespace hagemi::install_journal
#endif
