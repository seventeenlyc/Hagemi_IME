#pragma once
// The readiness file is an ordinary-user-readable projection of an installer
// terminal state, NOT an install journal and not an authority by itself.
// The writer must hold the existing exclusive privileged lease and independently
// verify the active generation and registration before issuing a proposal.
#include "../installer_journal/terminal_rollover.hpp"
#include <optional>
#include <string>
#include <string_view>

namespace hagemi::installer_session::runtime_ready {
using hagemi::install_journal::DigestSnapshot;
using hagemi::install_journal::Record;
inline constexpr std::string_view kHeader="HAGEMI-RUNTIME-READY-1\n";
inline constexpr std::string_view kFileName="runtime-ready.v1";
inline constexpr std::size_t kSize=kHeader.size()+64+1;
struct Ready {
  std::string manifest_digest;
};
inline std::optional<std::string> encode(const Ready& ready) {
  if(!hagemi::install_journal::hex_id(ready.manifest_digest,64))return std::nullopt;
  return std::string(kHeader)+ready.manifest_digest+"\n";
}
inline std::optional<Ready> decode(std::string_view text) {
  if(text.size()!=kSize||text.substr(0,kHeader.size())!=kHeader||
     text.back()!='\n')return std::nullopt;
  const auto digest=text.substr(kHeader.size(),64);
  if(!hagemi::install_journal::hex_id(digest,64))return std::nullopt;
  return Ready{std::string(digest)};
}
inline bool matches(const Ready& ready,std::string_view independently_verified_manifest) noexcept {
  return hagemi::install_journal::hex_id(ready.manifest_digest,64)&&
     hagemi::install_journal::hex_id(independently_verified_manifest,64)&&
     ready.manifest_digest==independently_verified_manifest;
}

// No effect is authorized by these proposals. A valid terminal record and
// an independently verified full digest snapshot under the same lease must
// agree. Parked/staged cleanup is part of being ready; unknown is not absence.
enum class DesiredKind { blocked, absent, publish };
struct Desired {DesiredKind kind;std::optional<Ready> record;};
inline Desired desired_after_terminal(const Record& terminal,
                                     const std::optional<DigestSnapshot>& observed) {
  using namespace hagemi::install_journal;
  const auto active=terminal_active_digest(terminal);
  if(!active||!observed||observed->active!=*active||
     observed->registration!=*active||observed->parked!="-"||observed->staged!="-")
    return {DesiredKind::blocked,std::nullopt};
  if(*active=="-")return {DesiredKind::absent,std::nullopt};
  if(!hex_id(*active,64))return {DesiredKind::blocked,std::nullopt};
  return {DesiredKind::publish,Ready{*active}};
}

// Before any actual upgrade, removal, or fresh transaction mutation, invalidate
// the existing readiness file while holding the exclusive privileged lease.
// Absent is an explicit verified state. Unreadable, wrong digest, wrong ACL or
// malformed files must be reported as blocked, not silently replaced.
enum class ReadState { absent, present, blocked };
struct Readback {ReadState state;std::optional<Ready> record;};
enum class Invalidation { blocked, already_absent, remove_matching };
inline Invalidation before_mutation(const Readback& current,
                                    const std::optional<std::string>& trusted_active) noexcept {
  if(!trusted_active||(*trusted_active!="-"&&
      !hagemi::install_journal::hex_id(*trusted_active,64)))return Invalidation::blocked;
  if(current.state==ReadState::absent&&!current.record)return Invalidation::already_absent;
  if(current.state==ReadState::present&&current.record&&
      matches(*current.record,*trusted_active))return Invalidation::remove_matching;
  return Invalidation::blocked;
}
} // namespace hagemi::installer_session::runtime_ready
