#pragma once

#include "settings_broker/contract/broker_contract_types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hagemi::settings_broker::snapshot {

namespace contract = hagemi::settings_broker::contract;

enum class BridgeStatus {
    Ok = 0,
    Uninitialized,
    InvalidServiceToken,
    ServiceTokenReused,
    NonMockProviderRejected,
    CloudCallsRejected,
    SettingsLoadFailed,
    SettingsInvalid,
    AuthorityDisabled,
    InvalidTtl,
    GenerationOutOfOrder,
    GenerationConflict,
    OverflowHalted,
    SnapshotExpired,
    ContractError,
    UnsupportedPermissionsRejected,
};

inline const char* bridge_status_name(BridgeStatus s) noexcept {
    switch (s) {
        case BridgeStatus::Ok: return "ok";
        case BridgeStatus::Uninitialized: return "uninitialized";
        case BridgeStatus::InvalidServiceToken: return "invalid_service_token";
        case BridgeStatus::ServiceTokenReused: return "service_token_reused";
        case BridgeStatus::NonMockProviderRejected: return "non_mock_provider_rejected";
        case BridgeStatus::CloudCallsRejected: return "cloud_calls_rejected";
        case BridgeStatus::SettingsLoadFailed: return "settings_load_failed";
        case BridgeStatus::SettingsInvalid: return "settings_invalid";
        case BridgeStatus::AuthorityDisabled: return "authority_disabled";
        case BridgeStatus::InvalidTtl: return "invalid_ttl";
        case BridgeStatus::GenerationOutOfOrder: return "generation_out_of_order";
        case BridgeStatus::GenerationConflict: return "generation_conflict";
        case BridgeStatus::OverflowHalted: return "overflow_halted";
        case BridgeStatus::SnapshotExpired: return "snapshot_expired";
        case BridgeStatus::ContractError: return "contract_error";
        case BridgeStatus::UnsupportedPermissionsRejected: return "unsupported_permissions_rejected";
    }
    return "contract_error";
}

struct BridgeLimits {
    static constexpr std::size_t kServiceTokenHexLen = 32U;
    static constexpr std::size_t kMaxRememberedTokens = 64U;
    static constexpr std::uint64_t kDefaultAuthorityTtlMs = 5000U;
    static constexpr std::uint64_t kMaxAuthorityTtlMs =
        contract::ContractLimits::kMaxAuthorityTtlMs;
};

// Strict 32-character lowercase hexadecimal service instance token check.
// Full string equality is ALWAYS used for identity — NEVER truncate or hash to uint64_t.
inline bool is_valid_service_instance_token(const std::string& token) noexcept {
    if (token.size() != BridgeLimits::kServiceTokenHexLen) {
        return false;
    }
    for (unsigned char c : token) {
        const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!is_hex) {
            return false;
        }
    }
    return true;
}

// Consistent point-in-time view returned under mutex (no torn fields across threads).
struct BridgeSnapshotView {
    bool initialized = false;
    bool effective_enabled = false;
    bool overflow_halted = false;
    bool faulted = false;
    std::string service_instance_token;
    std::uint64_t local_instance_id = 0U;
    std::uint64_t control_generation = 0U;
    contract::AuthoritySnapshot authority;
};

struct BridgeResult {
    BridgeStatus status = BridgeStatus::Ok;
    contract::ContractStatus contract_status = contract::ContractStatus::Ok;
    std::string_view status_code = "ok";

    bool ok() const noexcept { return status == BridgeStatus::Ok; }

    static BridgeResult make(BridgeStatus bs,
                             contract::ContractStatus cs = contract::ContractStatus::Ok) noexcept {
        return BridgeResult{bs, cs, bridge_status_name(bs)};
    }
};

}  // namespace hagemi::settings_broker::snapshot
