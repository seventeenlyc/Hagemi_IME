#pragma once
#include "../installer_registration/registration_transaction.hpp"
#include "../installer_journal/install_journal.hpp"

namespace hagemi::installer_session {
// Caller supplies the two explicit machine COM views and exact TIP profile
// observation, with all user-shadow checks performed by the native observer.
// A positive COM match must refer to the fixed DLL paths inside "active",
// not just this product's GUID. active is from a held VerifiedGeneration
// proof bound to independently trusted record digests (or exact absence).
// Incomplete, foreign, or unknown evidence never becomes a journal state.
inline std::optional<hagemi::install_journal::Image> registration_image(
    const hagemi::installer::Snapshot& registration,
    hagemi::install_journal::Image active) noexcept {
  using hagemi::install_journal::Image;
  if(active!=Image::absent&&active!=Image::previous&&active!=Image::incoming)
    return std::nullopt;
  if(registration.absent())return Image::absent;
  if(registration.registered()&&(active==Image::previous||active==Image::incoming))
    return active;
  return std::nullopt;
}
} // namespace hagemi::installer_session
