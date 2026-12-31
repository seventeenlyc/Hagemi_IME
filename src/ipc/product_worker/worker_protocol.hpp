#pragma once
// Small closed production protocol. The only admitted peer of the current
// production endpoint is the protected server controller. A frontend cannot
// send reload/focus commands to this endpoint. Live provider authority remains
// OFF. Only the explicit controller intent query reads non-secret settings;
// no command reads credentials or user input or grants authority.
#include <string_view>
namespace hagemi::ipc::product_worker {
enum class PeerRole { Controller, SuggestionOnly };
enum class Command { Invalid, Status, Revoke, Stop, SettingsIntent };
inline Command decode_command(PeerRole role, std::string_view message) noexcept {
    if (message == "HAGEMI-WORKER/1 STATUS") return Command::Status;
    if (role != PeerRole::Controller) return Command::Invalid;
    if (message == "HAGEMI-WORKER/1 REVOKE") return Command::Revoke;
    if (message == "HAGEMI-WORKER/1 STOP") return Command::Stop;
    if (message == "HAGEMI-WORKER/1 SETTINGS_INTENT") return Command::SettingsIntent;
    return Command::Invalid;
}
inline constexpr std::string_view kStatusOff = "HAGEMI-WORKER/1 OFF";
inline constexpr std::string_view kRevoked = "HAGEMI-WORKER/1 REVOKED";
inline constexpr std::string_view kStopped = "HAGEMI-WORKER/1 STOPPED";
// Intent is deliberately distinct from effective OFF runtime authority.
enum class SettingsIntent { Unavailable, Disabled, Requested };
inline constexpr std::string_view kIntentQuery="HAGEMI-WORKER/1 SETTINGS_INTENT";
inline constexpr std::string_view kIntentUnavailable="HAGEMI-WORKER/1 INTENT_UNAVAILABLE";
inline constexpr std::string_view kIntentDisabled="HAGEMI-WORKER/1 INTENT_DISABLED";
inline constexpr std::string_view kIntentRequested="HAGEMI-WORKER/1 INTENT_REQUESTED";
inline std::string_view encode_intent(SettingsIntent state) noexcept {
    switch(state) {
        case SettingsIntent::Disabled: return kIntentDisabled;
        case SettingsIntent::Requested: return kIntentRequested;
        default: return kIntentUnavailable;
    }
}
inline bool decode_intent(std::string_view frame,SettingsIntent& out) noexcept {
    out=SettingsIntent::Unavailable;
    if(frame==kIntentUnavailable) return true;
    if(frame==kIntentDisabled) {out=SettingsIntent::Disabled;return true;}
    if(frame==kIntentRequested) {out=SettingsIntent::Requested;return true;}
    return false;
}
} // namespace hagemi::ipc::product_worker
