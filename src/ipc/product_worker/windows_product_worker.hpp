#pragma once
#ifdef _WIN32
#include "windows_product_peer.hpp"
#include "worker_protocol.hpp"
#include "windows_settings_intent.hpp"
#include <charconv>
#include <cstdint>
#include <optional>

namespace hagemi::ipc::product_worker {

// The parent passes an inherited HANDLE, not a PID that the child would open.
// Exact peer identity and canonical protected product images are both required.
inline std::optional<std::uintptr_t> parse_parent_handle(std::string_view s) noexcept {
    if (s.empty() || s.size() > 20 || s.front() == '0') return std::nullopt;
    std::uintptr_t value = 0;
    const auto parsed = std::from_chars(s.data(), s.data()+s.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != s.data()+s.size() ||
        value == 0 || value == static_cast<std::uintptr_t>(-1)) return std::nullopt;
    return value;
}

// Called only from the production Worker entry. A malformed invocation,
// arbitrary host process, or unprotected location cannot establish a channel.
inline int run_product_worker(std::string_view address_ascii, std::string_view handle_ascii) noexcept {
    try {
        if (address_ascii.empty() || address_ascii.size() > 256) return 2;
        for (const unsigned char c : address_ascii)
            if (c < 0x20 || c > 0x7e) return 2;
        const auto parsed = parse_parent_handle(handle_ascii);
        if (!parsed) return 2;
        auto proof = ProductImages::verify_current(ProductRole::Worker);
        if (!proof) return 3;
        // Only take ownership after the caller's supplied handle is verified.
        const HANDLE inherited = reinterpret_cast<HANDLE>(*parsed);
        if (!proof->matches(inherited, ProductRole::Server)) return 3;
        wc::Handle parent(inherited);
        if (!SetHandleInformation(parent.get(), HANDLE_FLAG_INHERIT, 0)) return 3;
        const std::wstring address(address_ascii.begin(), address_ascii.end());
        auto channel = wc::connect_peer(address, parent.get());
        if (!channel) return 4;
        // All actual services remain disabled. A future separately reviewed
        // runtime will map explicit privileged control to ProviderWorkerSession.
        // Only the explicit intent query touches nonsecret settings; no
        // credential routines or network are linked by this entry.
        std::string message;
        for (;;) {
            if (!channel.read(message, wc::kMaxOperationMs)) return 0;
            switch (decode_command(PeerRole::Controller, message)) {
                case Command::Status:
                    if (!channel.write(kStatusOff, 1000)) return 5;
                    break;
                case Command::SettingsIntent:
                    if(!channel.write(encode_intent(read_settings_intent()),1000)) return 5;
                    break;
                case Command::Revoke:
                    if (!channel.write(kRevoked, 1000)) return 5;
                    break;
                case Command::Stop:
                    if (!channel.write(kStopped, 1000)) return 5;
                    // Keep the verified peer live through the controller's
                    // receive-side check. The controller closes after ACK.
                    // No additional command is accepted in this terminal phase.
                    return channel.read(message, 2000) ? 6 : 0;
                default:
                    return 6; // unknown command closes the channel
            }
        }
    } catch (...) { return 7; }
}
} // namespace hagemi::ipc::product_worker
#endif
