#pragma once
// Small closed production protocol. The only admitted peer of the current
// production endpoint is the protected server controller. A frontend cannot
// send reload/focus commands to this endpoint. Live provider authority remains
// OFF, and these commands never read settings, credentials or user input yet.
#include <string_view>
namespace hagemi::ipc::product_worker {
enum class PeerRole { Controller, SuggestionOnly };
enum class Command { Invalid, Status, Revoke, Stop };
inline Command decode_command(PeerRole role, std::string_view message) noexcept {
    if (message == "HAGEMI-WORKER/1 STATUS") return Command::Status;
    if (role != PeerRole::Controller) return Command::Invalid;
    if (message == "HAGEMI-WORKER/1 REVOKE") return Command::Revoke;
    if (message == "HAGEMI-WORKER/1 STOP") return Command::Stop;
    return Command::Invalid;
}
inline constexpr std::string_view kStatusOff = "HAGEMI-WORKER/1 OFF";
inline constexpr std::string_view kRevoked = "HAGEMI-WORKER/1 REVOKED";
inline constexpr std::string_view kStopped = "HAGEMI-WORKER/1 STOPPED";
} // namespace hagemi::ipc::product_worker
