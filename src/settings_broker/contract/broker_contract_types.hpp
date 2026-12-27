#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace hagemi::settings_broker::contract {

enum class ContractStatus {
    Ok = 0,
    Uninitialized,
    AuthorityDisabled,
    AuthorityUnavailable,
    SnapshotExpired,
    ClockAnomaly,
    InstanceMismatch,
    GenerationMismatch,
    GenerationConflict,
    GenerationOutOfOrder,
    OverflowHalted,
    InvalidInput,
    CapacityExceeded,
    RequestRevoked,
    RequestExpired,
    RequestNotFound,
    RequestAlreadyUsed,
    CandidateNotFound,
    CandidateAlreadyConsumed,
    CandidateMismatch,
};

inline const char* contract_status_name(ContractStatus s) noexcept {
    switch (s) {
        case ContractStatus::Ok: return "ok";
        case ContractStatus::Uninitialized: return "uninitialized";
        case ContractStatus::AuthorityDisabled: return "authority_disabled";
        case ContractStatus::AuthorityUnavailable: return "authority_unavailable";
        case ContractStatus::SnapshotExpired: return "snapshot_expired";
        case ContractStatus::ClockAnomaly: return "clock_anomaly";
        case ContractStatus::InstanceMismatch: return "instance_mismatch";
        case ContractStatus::GenerationMismatch: return "generation_mismatch";
        case ContractStatus::GenerationConflict: return "generation_conflict";
        case ContractStatus::GenerationOutOfOrder: return "generation_out_of_order";
        case ContractStatus::OverflowHalted: return "overflow_halted";
        case ContractStatus::InvalidInput: return "invalid_input";
        case ContractStatus::CapacityExceeded: return "capacity_exceeded";
        case ContractStatus::RequestRevoked: return "request_revoked";
        case ContractStatus::RequestExpired: return "request_expired";
        case ContractStatus::RequestNotFound: return "request_not_found";
        case ContractStatus::RequestAlreadyUsed: return "request_already_used";
        case ContractStatus::CandidateNotFound: return "candidate_not_found";
        case ContractStatus::CandidateAlreadyConsumed: return "candidate_already_consumed";
        case ContractStatus::CandidateMismatch: return "candidate_mismatch";
    }
    return "authority_unavailable";
}

struct ContractLimits {
    static constexpr std::size_t kMaxTrackedRequests = 128U;
    static constexpr std::size_t kMaxPendingCandidates = 128U;
    static constexpr std::size_t kMaxPayloadBytes = 4096U;
    static constexpr std::uint64_t kMaxAuthorityTtlMs = 10000U;
    static constexpr std::uint64_t kMaxRequestTtlMs = 5000U;
};

// Monotonic clock abstraction for deterministic testing (ms).
class IMonotonicClock {
public:
    virtual ~IMonotonicClock() = default;
    virtual std::uint64_t now_ms() const noexcept = 0;
};

// Authoritative configuration snapshot published only by the trusted controller.
struct AuthoritySnapshot {
    std::uint64_t broker_instance_id = 0U;
    std::uint64_t config_generation = 0U;
    bool effective_enabled = false;
    bool available = false;
    std::uint64_t expires_at_ms = 0U;

    bool operator==(const AuthoritySnapshot& rhs) const noexcept {
        return broker_instance_id == rhs.broker_instance_id &&
               config_generation == rhs.config_generation &&
               effective_enabled == rhs.effective_enabled &&
               available == rhs.available &&
               expires_at_ms == rhs.expires_at_ms;
    }

    bool operator!=(const AuthoritySnapshot& rhs) const noexcept {
        return !(*this == rhs);
    }
};

// 5-tuple request identity bound to a specific broker instance and config generation.
// Reuses existing request_id / seq / epoch concepts without duplicating PR#2 encoding.
struct BoundRequestId {
    std::uint64_t broker_instance_id = 0U;
    std::uint64_t config_generation = 0U;
    std::uint64_t session_seq = 0U;
    std::uint64_t revision = 0U;
    std::uint64_t request_id = 0U;

    bool is_well_formed() const noexcept {
        return broker_instance_id != 0U &&
               config_generation != 0U &&
               session_seq != 0U &&
               revision != 0U &&
               request_id != 0U;
    }

    bool operator==(const BoundRequestId& rhs) const noexcept {
        return broker_instance_id == rhs.broker_instance_id &&
               config_generation == rhs.config_generation &&
               session_seq == rhs.session_seq &&
               revision == rhs.revision &&
               request_id == rhs.request_id;
    }

    bool operator!=(const BoundRequestId& rhs) const noexcept {
        return !(*this == rhs);
    }
};

struct CandidatePayload {
    BoundRequestId id;
    std::uint64_t expires_at_ms = 0U;
    std::string text;
};

struct ContractResult {
    ContractStatus status = ContractStatus::Ok;
    std::string_view status_code = "ok";

    bool ok() const noexcept { return status == ContractStatus::Ok; }

    static ContractResult make(ContractStatus st) noexcept {
        return ContractResult{st, contract_status_name(st)};
    }
};

}  // namespace hagemi::settings_broker::contract
