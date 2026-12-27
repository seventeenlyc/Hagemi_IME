#pragma once
#include <array>
#include <cstdint>

namespace hagemi::installer {
enum class Arch { x64, x86 };
enum class Ownership { absent, owned, foreign, unknown };
enum class Profile { absent, owned, unknown };
// The product TIP tree must be visible in both explicit machine views.
// Some Windows registry paths are shared; do not assume a single successful
// view read proves visibility in the other. Invalid content is rejected first.
constexpr Profile profile_views(bool present64,bool present86) noexcept {
  if (present64 != present86) return Profile::unknown;
  return present64 ? Profile::owned : Profile::absent;
}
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
  const auto same = [](Snapshot a, Snapshot b) {
    return a.x64 == b.x64 && a.x86 == b.x86 && a.profile == b.profile;
  };
  const auto unambiguous = [](Snapshot s) {
    return s.x64 != Ownership::foreign && s.x86 != Ownership::foreign &&
           s.x64 != Ownership::unknown && s.x86 != Ownership::unknown &&
           s.profile != Profile::unknown;
  };
  const auto desired = request == Request::install ? Ownership::owned : Ownership::absent;
  const auto desired_profile = request == Request::install ? Profile::owned : Profile::absent;
  Snapshot expected = before;
  std::size_t attempted = 0;
  bool applied = true;
  for (Arch a : order) {
    const Snapshot current = backend.inspect();
    // No compensation for changes not caused by this transaction.
    if (!same(current, expected)) return attempted == 0 ? Result::refused
                                                        : Result::failed_not_restored;
    ++attempted; // even a failed operation may mutate the attempted view
    const bool ok = request == Request::install ? backend.register_owned(a)
                                                : backend.unregister_owned(a);
    const Snapshot after = backend.inspect();
    const Arch other = a == Arch::x64 ? Arch::x86 : Arch::x64;
    if (!unambiguous(after) || after.at(other) != current.at(other))
      return Result::failed_not_restored;
    if (!ok) {
      expected = after;
      applied = false;
      break;
    }
    (a == Arch::x64 ? expected.x64 : expected.x86) = desired;
    expected.profile = desired_profile;
    if (!same(after, expected)) {
      expected = after;
      applied = false;
      break;
    }
  }
  if (applied) return at_goal(backend.inspect()) ? Result::applied : Result::failed_not_restored;

  // Only compensate views actually attempted. Restoration of the shared
  // profile is a side effect of those exact product operations.
  while (attempted > 0) {
    const Arch a = order[--attempted];
    const Snapshot current = backend.inspect();
    if (!same(current, expected) || !unambiguous(current)) return Result::failed_not_restored;
    const Arch other = a == Arch::x64 ? Arch::x86 : Arch::x64;
    if (request == Request::install && current.at(a) == Ownership::owned) {
      backend.unregister_owned(a);
    } else if (request == Request::uninstall &&
               (current.at(a) == Ownership::absent || current.profile != Profile::owned)) {
      backend.register_owned(a);
    }
    expected = backend.inspect();
    if (!unambiguous(expected) || expected.at(other) != current.at(other))
      return Result::failed_not_restored;
  }
  return at_start(backend.inspect()) ? Result::failed_restored : Result::failed_not_restored;
}
}  // namespace hagemi::installer
