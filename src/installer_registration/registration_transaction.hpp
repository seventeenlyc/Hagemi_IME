#pragma once
#include <array>
#include <cstdint>

namespace hagemi::installer {
enum class Arch { x64, x86 };
enum class Ownership { absent, owned, foreign, unknown };
enum class Profile { absent, owned, unknown };
struct Snapshot {
  Ownership x64;
  Ownership x86;
  Profile profile;
  [[nodiscard]] bool absent() const noexcept {
    return x64 == Ownership::absent && x86 == Ownership::absent && profile == Profile::absent;
  }
  [[nodiscard]] bool registered() const noexcept {
    return x64 == Ownership::owned && x86 == Ownership::owned && profile == Profile::owned;
  }
  [[nodiscard]] Ownership at(Arch a) const noexcept {
    return a == Arch::x64 ? x64 : x86;
  }
};
enum class Result { applied, unchanged, refused, failed_restored, failed_not_restored };
enum class Request { install, uninstall };

// Backend must only operate on the exact installed product DLLs and the
// product-specific CLSID/profile; it must not treat process exit status as
// evidence of current ownership. A failed operation may have partial effects.
// Callers own the installed binary directory for the lifetime of this operation.
class RegistrationBackend {
 public:
  virtual ~RegistrationBackend() = default;
  virtual Snapshot inspect() noexcept = 0;
  virtual bool register_owned(Arch) noexcept = 0;
  virtual bool unregister_owned(Arch) noexcept = 0;
};

// Deliberately refuse ambiguous or partially pre-existing state. Repair of
// registrations from an earlier interrupted operation is a separate recovery
// workflow. Fresh installs and fully-owned uninstalls are compensating
// transactions; even a failed command that partially mutated state is checked.
inline Result transact(RegistrationBackend& backend, Request request) noexcept {
  const Snapshot before = backend.inspect();
  const auto at_goal = [request](Snapshot s) {
    return request == Request::install ? s.registered() : s.absent();
  };
  const auto at_start = [request](Snapshot s) {
    return request == Request::install ? s.absent() : s.registered();
  };
  if (at_goal(before)) return Result::unchanged;
  if (!at_start(before)) return Result::refused;

  constexpr std::array install_order{Arch::x64, Arch::x86};
  constexpr std::array uninstall_order{Arch::x86, Arch::x64};
  const auto& order = request == Request::install ? install_order : uninstall_order;
  bool applied = true;
  for (Arch a : order) {
    const Snapshot current = backend.inspect();
    const Ownership observed = current.at(a);
    // Another process may have altered either view after the initial check.
    if (current.x64 == Ownership::foreign || current.x86 == Ownership::foreign ||
        current.x64 == Ownership::unknown || current.x86 == Ownership::unknown ||
        current.profile == Profile::unknown ||
        observed != (request == Request::install ? Ownership::absent : Ownership::owned)) {
      applied = false;
      break;
    }
    if (!(request == Request::install ? backend.register_owned(a)
                                      : backend.unregister_owned(a))) {
      applied = false;
      break;
    }
  }
  if (applied && at_goal(backend.inspect())) return Result::applied;

  // Roll back a fresh install only by unregistering observed owned views,
  // in reverse order. Never delete or call into a foreign/unknown registration.
  if (request == Request::install) {
    for (Arch a : uninstall_order) {
      const Snapshot current = backend.inspect();
      if (current.x64 == Ownership::foreign || current.x86 == Ownership::foreign ||
          current.x64 == Ownership::unknown || current.x86 == Ownership::unknown ||
          current.profile == Profile::unknown) return Result::failed_not_restored;
      if (current.at(a) == Ownership::owned) backend.unregister_owned(a);
    }
  } else {
    // Both views were owned before uninstall. Reapply BOTH registrations:
    // one DllUnregisterServer can remove the shared TSF profile even when
    // the other architecture's COM key still exists.
    for (Arch a : install_order) {
      const Snapshot current = backend.inspect();
      if (current.x64 == Ownership::foreign || current.x86 == Ownership::foreign ||
          current.x64 == Ownership::unknown || current.x86 == Ownership::unknown ||
          current.profile == Profile::unknown) return Result::failed_not_restored;
      backend.register_owned(a);
    }
  }
  return at_start(backend.inspect()) ? Result::failed_restored : Result::failed_not_restored;
}
}  // namespace hagemi::installer
