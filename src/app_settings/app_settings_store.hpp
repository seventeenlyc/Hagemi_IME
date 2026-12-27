#pragma once

#include "app_settings_codec.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hagemi::app_settings {

// Only a direct, ordinary filename in an existing caller-owned directory.
// The caller must provide a stable private directory (not a shared temp root).
// POSIX operations are anchored to an opened directory descriptor. On Windows
// the directory handle forbids rename/delete and reparse points are rejected;
// stable trusted ancestors are required. No claim of hostile same-user isolation.
class AppSettingsStore {
public:
    AppSettingsStore(std::filesystem::path allowed_root_dir,
                     std::filesystem::path target_file_path)
        : root_(std::move(allowed_root_dir)), target_(std::move(target_file_path)) {}
    AppSettingsStore(const AppSettingsStore&) = delete;
    AppSettingsStore& operator=(const AppSettingsStore&) = delete;

    // Shared directory predicate for the store and isolated UI/child launch.
    // No filesystem writes; actual operations reopen and validate the directory.
    static bool validate_root(const std::filesystem::path& input, std::filesystem::path& root) {
        root.clear();
        if (input.empty()) return false;
        for (const auto& part : input) if (part == "..") return false;
        std::error_code ec;
        const auto absolute = std::filesystem::absolute(input, ec);
        if (ec) return false;
        for (const auto& part : absolute) if (part == "..") return false;
        auto normalized = absolute.lexically_normal();
        while (normalized.has_relative_path() && normalized.filename().empty())
            normalized = normalized.parent_path();
        if (normalized == normalized.root_path()) return false;
#ifdef _WIN32
        // Restrict this local settings slice to normal drive paths, not UNC
        // shares, device namespaces or volume roots.
        const auto drive = normalized.root_name().native();
        if (drive.size() != 2 || drive[1] != L':' ||
            !((drive[0] >= L'A' && drive[0] <= L'Z') ||
              (drive[0] >= L'a' && drive[0] <= L'z'))) return false;
#endif
        if (!std::filesystem::is_directory(std::filesystem::symlink_status(normalized, ec)) || ec ||
            !open_root(normalized).valid()) return false;
        root = std::move(normalized);
        return true;
    }

    void set_simulate_replace_failure_for_test(bool fail) noexcept {
        simulate_failure_.store(fail, std::memory_order_release);
    }

    SettingsResult load() const {
        std::lock_guard<std::mutex> lock(process_mutex_);
        try {
            std::filesystem::path root;
            std::string name;
            if (!locate(root, name)) return SettingsResult::failure(SettingsStatus::PathRejected);
            NativeHandle dir = open_root(root);
            if (!dir.valid()) return SettingsResult::failure(SettingsStatus::PathRejected);
            NativeHandle file;
#ifdef _WIN32
            const auto path = root / name;
            file = NativeHandle(::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!file.valid()) {
                const DWORD e = ::GetLastError();
                return SettingsResult::failure(e == ERROR_FILE_NOT_FOUND ? SettingsStatus::MissingFile : SettingsStatus::IoError);
            }
            if (!regular(file)) return SettingsResult::failure(SettingsStatus::PathRejected);
#else
            file = NativeHandle(::openat(dir.h, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
            if (!file.valid()) return SettingsResult::failure(errno == ENOENT ? SettingsStatus::MissingFile : SettingsStatus::PathRejected);
            if (!regular(file)) return SettingsResult::failure(SettingsStatus::PathRejected);
#endif
            std::array<char, kMaxFileBytes + 1> buffer{};
            std::size_t used = 0;
            while (used < buffer.size()) {
#ifdef _WIN32
                DWORD got = 0;
                if (!::ReadFile(file.h, buffer.data() + used, static_cast<DWORD>(buffer.size() - used), &got, nullptr))
                    return SettingsResult::failure(SettingsStatus::IoError);
#else
                const auto got = ::read(file.h, buffer.data() + used, buffer.size() - used);
                if (got < 0) {
                    if (errno == EINTR) continue;
                    return SettingsResult::failure(SettingsStatus::IoError);
                }
#endif
                if (got == 0) break;
                used += static_cast<std::size_t>(got);
            }
            if (used > kMaxFileBytes) return SettingsResult::failure(SettingsStatus::FileTooLarge);
            return decode_settings(std::string(buffer.data(), used));
        } catch (...) {
            return SettingsResult::failure(SettingsStatus::InternalError);
        }
    }

    SettingsResult save(const AppSettings& settings) {
        std::lock_guard<std::mutex> lock(process_mutex_);
        try {
            std::filesystem::path root;
            std::string name;
            if (!locate(root, name)) return SettingsResult::failure(SettingsStatus::PathRejected);
            std::string encoded;
            SettingsStatus error = SettingsStatus::Ok;
            if (!encode_settings(settings, encoded, &error)) return SettingsResult::failure(error);
            NativeHandle dir = open_root(root);
            if (!dir.valid()) return SettingsResult::failure(SettingsStatus::PathRejected);
            if (!ordinary_or_absent(dir, root, name)) return SettingsResult::failure(SettingsStatus::PathRejected);
            std::string tmp;
            NativeHandle file;
            // Exclusive creation, never opening/truncating a preexisting file or link.
            // Per-process monotonic series plus time avoids collisions; exclusivity is
            // the security property even when another writer guesses a filename.
            for (unsigned attempt=0; attempt<32; ++attempt) {
                tmp = name + ".tmp." + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()) +
                    "." + std::to_string(sequence_.fetch_add(1, std::memory_order_relaxed));
#ifdef _WIN32
                file = NativeHandle(::CreateFileW((root / tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
                if (file.valid()) break;
                if (::GetLastError() != ERROR_FILE_EXISTS && ::GetLastError() != ERROR_ALREADY_EXISTS)
                    return SettingsResult::failure(SettingsStatus::IoError);
#else
                file = NativeHandle(::openat(dir.h, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
                if (file.valid()) break;
                if (errno != EEXIST) return SettingsResult::failure(SettingsStatus::IoError);
#endif
            }
            if (!file.valid()) return SettingsResult::failure(SettingsStatus::IoError);
            struct Cleanup {
                NativeHandle& dir;
                const std::filesystem::path& root;
                const std::string& tmp;
                bool active = true;
                ~Cleanup() noexcept {
                    if (!active) return;
#ifdef _WIN32
                    try { ::DeleteFileW((root / tmp).c_str()); } catch (...) {}
#else
                    ::unlinkat(dir.h, tmp.c_str(), 0);
#endif
                }
            } cleaner{dir,root,tmp};
            // Close even on write failure before Cleanup tries to remove.
            bool ok = write_all(file, encoded);
            ok = file.close() && ok;
            if (!ok) return SettingsResult::failure(SettingsStatus::IoError);
            if (simulate_failure_.load(std::memory_order_acquire))
                return SettingsResult::failure(SettingsStatus::AtomicReplaceFailed);
            if (!ordinary_or_absent(dir, root, name)) return SettingsResult::failure(SettingsStatus::PathRejected);
            auto success=SettingsResult::success(settings); // allocate before commit point
#ifdef _WIN32
            if (!::MoveFileExW((root / tmp).c_str(), (root / name).c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
#else
            if (::renameat(dir.h,tmp.c_str(),dir.h,name.c_str()) != 0)
#endif
                return SettingsResult::failure(SettingsStatus::AtomicReplaceFailed);
            cleaner.active=false;
            return success;
        } catch (...) {
            return SettingsResult::failure(SettingsStatus::InternalError);
        }
    }

private:
    struct NativeHandle {
#ifdef _WIN32
        HANDLE h=INVALID_HANDLE_VALUE;
        explicit NativeHandle(HANDLE x=INVALID_HANDLE_VALUE) : h(x) {}
        bool valid() const noexcept { return h!=INVALID_HANDLE_VALUE; }
        bool close() noexcept { if (!valid()) return true; HANDLE t=h;h=INVALID_HANDLE_VALUE;return !!::CloseHandle(t); }
#else
        int h=-1;
        explicit NativeHandle(int x=-1) : h(x) {}
        bool valid() const noexcept { return h>=0; }
        bool close() noexcept { if (!valid()) return true; int t=h;h=-1;return ::close(t)==0; }
#endif
        NativeHandle(const NativeHandle&)=delete;
        NativeHandle& operator=(const NativeHandle&)=delete;
        NativeHandle(NativeHandle&& x) noexcept { *this=std::move(x); }
        NativeHandle& operator=(NativeHandle&& x) noexcept {
            if (this!=&x) { (void)close(); h=x.h;
#ifdef _WIN32
                x.h=INVALID_HANDLE_VALUE;
#else
                x.h=-1;
#endif
            }
            return *this;
        }
        ~NativeHandle() { (void)close(); }
    };

    static bool allowed_name(const std::string& name) {
        if (name.empty() || name.size()>100 || name.front()=='.' || name.back()=='.') return false;
        for (unsigned char c:name)
            if (!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.')) return false;
        std::string stem=name.substr(0,name.find('.'));
        for (char& c:stem) if (c>='A'&&c<='Z') c=static_cast<char>(c-'A'+'a');
        if (stem=="con"||stem=="prn"||stem=="aux"||stem=="nul"||
            (stem.size()==4 && (stem.compare(0,3,"com")==0||stem.compare(0,3,"lpt")==0)&&
             stem[3]>='0'&&stem[3]<='9')) return false;
        return true;
    }
    bool locate(std::filesystem::path& root,std::string& name) const {
        if (target_.empty() || !validate_root(root_,root)) return false;
        for (const auto& part:target_) if (part=="..") return false;
        std::error_code ec;
        const auto original=std::filesystem::absolute(target_,ec);
        if (ec) return false;
        for (const auto& part:original) if (part=="..") return false;
        const auto target=original.lexically_normal();
        if (target.parent_path()!=root) return false;
        name=target.filename().string();
        return allowed_name(name);
    }

    static NativeHandle open_root(const std::filesystem::path& root) {
#ifdef _WIN32
        NativeHandle dir(::CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!dir.valid()||!::GetFileInformationByHandle(dir.h,&info)||
            !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))
            return NativeHandle();
        return dir;
#else
        return NativeHandle(::open(root.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
#endif
    }

    static bool regular(const NativeHandle& file) noexcept {
#ifdef _WIN32
        BY_HANDLE_FILE_INFORMATION i{};
        return ::GetFileType(file.h)==FILE_TYPE_DISK && ::GetFileInformationByHandle(file.h,&i) &&
            !(i.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) && i.nNumberOfLinks<=1;
#else
        struct stat st{};
        return ::fstat(file.h,&st)==0 && S_ISREG(st.st_mode) && st.st_nlink<=1;
#endif
    }

    static bool ordinary_or_absent(const NativeHandle& dir,const std::filesystem::path& root,const std::string& name) {
#ifdef _WIN32
        (void)dir;
        NativeHandle f(::CreateFileW((root/name).c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if (!f.valid()) return ::GetLastError()==ERROR_FILE_NOT_FOUND;
        return regular(f);
#else
        (void)root;
        struct stat st{};
        if (::fstatat(dir.h,name.c_str(),&st,AT_SYMLINK_NOFOLLOW)!=0) return errno==ENOENT;
        return S_ISREG(st.st_mode)&&st.st_nlink<=1;
#endif
    }

    static bool write_all(const NativeHandle& file,const std::string& s) noexcept {
        std::size_t pos=0;
        while(pos<s.size()) {
#ifdef _WIN32
            DWORD n=0;
            if (!::WriteFile(file.h,s.data()+pos,static_cast<DWORD>(s.size()-pos),&n,nullptr)) return false;
#else
            auto n=::write(file.h,s.data()+pos,s.size()-pos);
            if(n<0) { if(errno==EINTR)continue; return false; }
#endif
            if(n==0)return false;
            pos+=static_cast<std::size_t>(n);
        }
#ifdef _WIN32
        return !!::FlushFileBuffers(file.h);
#else
        return ::fsync(file.h)==0;
#endif
    }

    std::filesystem::path root_, target_;
    // Serialize same-process instances, including readers: Windows replacement
    // can legitimately fail when an independent reader holds a target handle.
    // Other processes may still get a sharing error; never delete the target.
    inline static std::mutex process_mutex_;
    inline static std::atomic<std::uint64_t> sequence_{1};
    std::atomic<bool> simulate_failure_{false};
};

}  // namespace hagemi::app_settings
