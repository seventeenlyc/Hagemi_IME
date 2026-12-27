#pragma once
#ifdef _WIN32
#include "windows_protected_root.hpp"

namespace hagemi::installer_root {
// Holds an existing protected lock file in a stable product container.
// The elevated caller must supply the canonical product-specific path and
// preprovision the fixed lock file with its protected ACL. Never create,
// replace, or delete this file during an installation or recovery. The
// container itself is not a generation directory to be renamed.
// This only serializes cooperating processes; it does not verify payloads,
// grant permission to mutate, recover journals, or protect against admins.
class InstallLease {
 public:
  InstallLease(const InstallLease&)=delete;
  InstallLease& operator=(const InstallLease&)=delete;
  InstallLease& operator=(InstallLease&&)=delete;
  InstallLease(InstallLease&& other) noexcept
      :root_(std::move(other.root_)),lock_(std::exchange(other.lock_,INVALID_HANDLE_VALUE)) {}
  ~InstallLease() {
    if(lock_!=INVALID_HANDLE_VALUE) {
      OVERLAPPED offset{};
      // Closing the guard also releases the byte-range lock if unlock fails.
      UnlockFileEx(lock_,0,1,0,&offset);
    }
  }

  static std::optional<InstallLease> try_acquire(const std::filesystem::path& expected_root) noexcept {
    try {
      auto guard=ProtectedRoot::open(expected_root);
      if(!guard) return std::nullopt;
      const auto file=guard->hold_payload(L"hagemi-install.lock");
      if(!file) return std::nullopt;
      OVERLAPPED offset{};
      // Synchronous handle opened with GENERIC_READ. Lock one byte even for
      // zero-length files; Windows permits locking beyond end of file.
      if(!LockFileEx(*file,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&offset))
        return std::nullopt;
      return std::optional<InstallLease>(InstallLease(std::move(*guard),*file));
    } catch(...) { return std::nullopt; }
  }
 private:
  InstallLease(ProtectedRoot&& root,HANDLE file) noexcept
      :root_(std::move(root)),lock_(file){}
  ProtectedRoot root_;
  HANDLE lock_=INVALID_HANDLE_VALUE;
};
} // namespace hagemi::installer_root
#endif
