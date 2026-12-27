#pragma once

#include "broker_contract_types.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace hagemi::settings_broker::contract {

// Pure in-memory configuration authority & 5-tuple generation gate (PR-A minimal slice).
//
// Thread-safety:
// - All public methods are synchronized internally with a single std::mutex so that
//   authority validation and one-time candidate consumption are strictly atomic
//   (atomic within this in-memory contract; the eventual OS commit is a separate boundary).
//
// Security & Fail-Closed Guarantees:
// - Trusted-controller in-memory contract ONLY (no named pipes, network, credentials,
//   OS settings, or real input events).
// - Starts uninitialized & OFF (effective_enabled = false).
// - Any unavailability, expiry, clock rollback / invalid clock, instance mismatch,
//   same-generation conflict, or counter overflow immediately transitions to fail-closed
//   OFF state and invalidates issued requests and pending candidates.
// - Explicit begin_new_instance() invalidates ALL previous state immediately.
// - Generation / request / session / revision counters NEVER wrap around past UINT64_MAX.
// - revoke() invalidates ALL issued requests and pending candidates simultaneously.
class BrokerAuthorityContract {
public:
    explicit BrokerAuthorityContract(const IMonotonicClock& clock) noexcept
        : clock_(clock) {}

    BrokerAuthorityContract(const BrokerAuthorityContract&) = delete;
    BrokerAuthorityContract& operator=(const BrokerAuthorityContract&) = delete;

    // Trusted controller supplies a strictly increasing instance ID for this contract
    // lifetime (never reuse a historical ID); immediately invalidating
    // all prior snapshots, issued requests, and pending candidates.
    ContractResult begin_new_instance(std::uint64_t new_instance_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (new_instance_id == 0U || new_instance_id <= highest_seen_instance_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        std::uint64_t now = 0U;
        if (!read_clock_locked(now)) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::ClockAnomaly);
        }
        if (overflow_halted_) {
            // Explicit restart clears overflow halt ONLY for a strictly new instance ID.
            overflow_halted_ = false;
        }
        clear_tracked_locked();
        snapshot_ = AuthoritySnapshot{};
        snapshot_.broker_instance_id = new_instance_id;
        published_snapshot_ = snapshot_;
        publication_status_ = ContractStatus::Uninitialized;
        highest_seen_instance_ = new_instance_id;
        current_session_seq_ = 0U;
        current_revision_ = 0U;
        snapshot_.config_generation = 0U;
        snapshot_.effective_enabled = false;
        snapshot_.available = false;
        snapshot_.expires_at_ms = 0U;
        initialized_ = true;
        next_request_id_ = 1U;
        highest_seen_generation_ = 0U;
        return ContractResult::make(ContractStatus::Ok);
    }

    // Trusted controller publishes an authoritative snapshot update.
    // Rules:
    // - Same instance & same generation with differing fields => GenerationConflict (fail-closed).
    // - Same instance & older generation => GenerationOutOfOrder (rejected; fail-closed).
    // - Expired or unavailable or invalid clock => fail-closed OFF.
    // - Changing broker_instance_id via update_snapshot without begin_new_instance =>
    //   InstanceMismatch (fail-closed).
    ContractResult update_snapshot(const AuthoritySnapshot& next) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (overflow_halted_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        std::uint64_t now = 0U;
        if (!read_clock_locked(now)) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::ClockAnomaly);
        }
        if (next.broker_instance_id == 0U || next.config_generation == 0U) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        if (!initialized_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::Uninitialized);
        }
        if (next.broker_instance_id != snapshot_.broker_instance_id) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::InstanceMismatch);
        }
        if (next.config_generation < highest_seen_generation_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::GenerationOutOfOrder);
        }
        if (published_snapshot_.config_generation != 0U &&
            next.config_generation == published_snapshot_.config_generation) {
            if (next != published_snapshot_) {
                fail_closed_locked();
                return ContractResult::make(ContractStatus::GenerationConflict);
            }
            // An exact replay never changes runtime state or extends the TTL.
            // A rejected publication stays rejected; revoke/fault cannot be undone by replay.
            if (publication_status_ != ContractStatus::Ok) {
                return ContractResult::make(publication_status_);
            }
            if (next.expires_at_ms <= now) {
                fail_closed_locked();
                return ContractResult::make(ContractStatus::SnapshotExpired);
            }
            if (!snapshot_.available) {
                return ContractResult::make(ContractStatus::AuthorityUnavailable);
            }
            if (next.effective_enabled && !snapshot_.effective_enabled) {
                return ContractResult::make(ContractStatus::AuthorityDisabled);
            }
            return ContractResult::make(ContractStatus::Ok);
        }

        // Keep the exact published record immutable throughout this generation.
        // Runtime revocation/failure modifies only the effective copy.
        highest_seen_generation_ = next.config_generation;
        published_snapshot_ = next;
        publication_status_ = ContractStatus::Ok;
        clear_tracked_locked();
        snapshot_ = next;
        if (!next.available) {
            publication_status_ = ContractStatus::AuthorityUnavailable;
            fail_closed_locked();
            return ContractResult::make(publication_status_);
        }
        if (next.expires_at_ms <= now) {
            publication_status_ = ContractStatus::SnapshotExpired;
            fail_closed_locked();
            return ContractResult::make(publication_status_);
        }
        if (next.expires_at_ms - now > ContractLimits::kMaxAuthorityTtlMs) {
            publication_status_ = ContractStatus::InvalidInput;
            fail_closed_locked();
            return ContractResult::make(publication_status_);
        }
        return ContractResult::make(ContractStatus::Ok);
    }

    // Checked generation increment helper: halts fail-closed instead of wrapping past UINT64_MAX.
    ContractResult advance_generation(bool effective_enabled,
                                      std::uint64_t ttl_ms,
                                      std::uint64_t& out_new_generation) {
        out_new_generation = 0U;
        std::lock_guard<std::mutex> lock(mutex_);
        if (overflow_halted_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        if (!initialized_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::Uninitialized);
        }
        std::uint64_t now = 0U;
        if (!read_clock_locked(now)) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::ClockAnomaly);
        }
        if (ttl_ms > std::numeric_limits<std::uint64_t>::max() - now) {
            overflow_halted_ = true;
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        if (ttl_ms == 0U || ttl_ms > ContractLimits::kMaxAuthorityTtlMs) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        if (highest_seen_generation_ == std::numeric_limits<std::uint64_t>::max()) {
            overflow_halted_ = true;
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        const std::uint64_t next_gen = highest_seen_generation_ + 1U;
        highest_seen_generation_ = next_gen;
        clear_tracked_locked();
        snapshot_.config_generation = next_gen;
        snapshot_.effective_enabled = effective_enabled;
        snapshot_.available = true;
        snapshot_.expires_at_ms = now + ttl_ms;
        published_snapshot_ = snapshot_;
        publication_status_ = ContractStatus::Ok;
        out_new_generation = next_gen;
        return ContractResult::make(ContractStatus::Ok);
    }

    // Trusted controller revokes all issued requests AND pending candidates simultaneously.
    void revoke_all() {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_.effective_enabled = false;
        clear_tracked_locked();
    }

    // Current effective enabled state after enforcing clock & expiry checks.
    bool is_effective_enabled() {
        std::lock_guard<std::mutex> lock(mutex_);
        return check_authority_active_locked().ok();
    }

    AuthoritySnapshot current_snapshot() {
        std::lock_guard<std::mutex> lock(mutex_);
        (void)check_authority_active_locked();
        return snapshot_;
    }

    // Issues a fresh 5-tuple request bound to the active authoritative snapshot.
    // Fails closed if authority is OFF, expired, unavailable, clock is anomalous,
    // or request counter would overflow UINT64_MAX. Successful issuance invalidates
    // earlier requests; stale session/revision attempts do not poison the latest request.
    ContractResult issue_request(std::uint64_t session_seq,
                                 std::uint64_t revision,
                                 std::uint64_t request_ttl_ms,
                                 BoundRequestId& out_id) {
        out_id = BoundRequestId{};
        std::lock_guard<std::mutex> lock(mutex_);
        const auto auth = check_authority_active_locked();
        if (!auth.ok()) {
            return auth;
        }
        if (session_seq == 0U || revision == 0U || request_ttl_ms == 0U) {
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        if (request_ttl_ms > ContractLimits::kMaxRequestTtlMs) {
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        if (next_request_id_ == 0U ||
            next_request_id_ == std::numeric_limits<std::uint64_t>::max()) {
            overflow_halted_ = true;
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        if (request_ttl_ms > std::numeric_limits<std::uint64_t>::max() - last_now_ms_) {
            overflow_halted_ = true;
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        if (session_seq < current_session_seq_ ||
            (session_seq == current_session_seq_ && revision < current_revision_)) {
            return ContractResult::make(ContractStatus::RequestRevoked);
        }
        // This slice owns one current composition and one latest request.
        // Successful issuance supersedes every earlier request, even within the same revision.
        clear_tracked_locked();
        current_session_seq_ = session_seq;
        current_revision_ = revision;

        BoundRequestId id;
        id.broker_instance_id = snapshot_.broker_instance_id;
        id.config_generation = snapshot_.config_generation;
        id.session_seq = session_seq;
        id.revision = revision;
        id.request_id = next_request_id_++;

        const std::uint64_t req_exp = last_now_ms_ + request_ttl_ms;
        const std::uint64_t bounded_exp =
            req_exp < snapshot_.expires_at_ms ? req_exp : snapshot_.expires_at_ms;
        requests_.push_back(TrackedRequest{id, bounded_exp, false});
        out_id = id;
        return ContractResult::make(ContractStatus::Ok);
    }

    // Registers a pending candidate bound to a previously issued active request 5-tuple.
    ContractResult register_candidate(const BoundRequestId& id,
                                      const std::string& payload_text) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto auth = check_authority_active_locked();
        if (!auth.ok()) {
            return auth;
        }
        if (!id.is_well_formed() || payload_text.empty() || payload_text.size() > ContractLimits::kMaxPayloadBytes) {
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        const auto id_chk = check_request_matches_snapshot_locked(id);
        if (!id_chk.ok()) {
            return id_chk;
        }
        TrackedRequest* req = find_request_locked(id);
        if (!req) {
            return ContractResult::make(ContractStatus::RequestNotFound);
        }
        if (req->used) {
            return ContractResult::make(ContractStatus::RequestAlreadyUsed);
        }
        if (req->expires_at_ms <= last_now_ms_) {
            return ContractResult::make(ContractStatus::RequestExpired);
        }
        if (find_candidate_locked(id)) {
            return ContractResult::make(ContractStatus::CandidateMismatch);
        }
        if (candidates_.size() >= ContractLimits::kMaxPendingCandidates) {
            return ContractResult::make(ContractStatus::CapacityExceeded);
        }
        candidates_.push_back(TrackedCandidate{CandidatePayload{id, req->expires_at_ms, payload_text}, false});
        return ContractResult::make(ContractStatus::Ok);
    }

    // Atomic one-time verification and consumption of a pending candidate.
    // Re-verifies clock, authority snapshot, expiry, exact 5-tuple binding, and single-use
    // flags under mutex_ before populating out_payload. On any error, out_payload is cleared.
    ContractResult verify_and_consume_candidate(const BoundRequestId& id,
                                                std::string& out_payload) {
        out_payload.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        const auto auth = check_authority_active_locked();
        if (!auth.ok()) {
            return auth;
        }
        if (!id.is_well_formed()) {
            return ContractResult::make(ContractStatus::InvalidInput);
        }
        const auto id_chk = check_request_matches_snapshot_locked(id);
        if (!id_chk.ok()) {
            return id_chk;
        }
        TrackedRequest* req = find_request_locked(id);
        if (!req) {
            return ContractResult::make(ContractStatus::RequestNotFound);
        }
        if (req->used) {
            return ContractResult::make(ContractStatus::RequestAlreadyUsed);
        }
        if (req->expires_at_ms <= last_now_ms_) {
            return ContractResult::make(ContractStatus::RequestExpired);
        }
        TrackedCandidate* cand = find_candidate_locked(id);
        if (!cand) {
            return ContractResult::make(ContractStatus::CandidateNotFound);
        }
        if (cand->consumed) {
            return ContractResult::make(ContractStatus::CandidateAlreadyConsumed);
        }
        if (cand->payload.expires_at_ms <= last_now_ms_) {
            return ContractResult::make(ContractStatus::RequestExpired);
        }

        // Strict single-use commit.
        req->used = true;
        cand->consumed = true;
        out_payload = std::move(cand->payload.text);
        return ContractResult::make(ContractStatus::Ok);
    }

private:
    struct TrackedRequest {
        BoundRequestId id;
        std::uint64_t expires_at_ms = 0U;
        bool used = false;
    };

    struct TrackedCandidate {
        CandidatePayload payload;
        bool consumed = false;
    };

    bool read_clock_locked(std::uint64_t& out_now) noexcept {
        const std::uint64_t now = clock_.now_ms();
        if (now == 0U || (has_last_now_ && now < last_now_ms_)) {
            return false;
        }
        has_last_now_ = true;
        last_now_ms_ = now;
        out_now = now;
        return true;
    }

    ContractResult check_authority_active_locked() {
        if (overflow_halted_) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::OverflowHalted);
        }
        if (!initialized_) {
            return ContractResult::make(ContractStatus::Uninitialized);
        }
        std::uint64_t now = 0U;
        if (!read_clock_locked(now)) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::ClockAnomaly);
        }
        if (!snapshot_.available) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::AuthorityUnavailable);
        }
        if (snapshot_.expires_at_ms <= now) {
            fail_closed_locked();
            return ContractResult::make(ContractStatus::SnapshotExpired);
        }
        if (!snapshot_.effective_enabled) {
            return ContractResult::make(ContractStatus::AuthorityDisabled);
        }
        return ContractResult::make(ContractStatus::Ok);
    }

    ContractResult check_request_matches_snapshot_locked(const BoundRequestId& id) const noexcept {
        if (id.broker_instance_id != snapshot_.broker_instance_id) {
            return ContractResult::make(ContractStatus::InstanceMismatch);
        }
        if (id.config_generation != snapshot_.config_generation) {
            return ContractResult::make(ContractStatus::GenerationMismatch);
        }
        return ContractResult::make(ContractStatus::Ok);
    }

    TrackedRequest* find_request_locked(const BoundRequestId& id) noexcept {
        for (auto& r : requests_) {
            if (r.id == id) {
                return &r;
            }
        }
        return nullptr;
    }

    TrackedCandidate* find_candidate_locked(const BoundRequestId& id) noexcept {
        for (auto& c : candidates_) {
            if (c.payload.id == id) {
                return &c;
            }
        }
        return nullptr;
    }

    void clear_tracked_locked() noexcept {
        requests_.clear();
        candidates_.clear();
    }

    void fail_closed_locked() noexcept {
        snapshot_.effective_enabled = false;
        snapshot_.available = false;
        clear_tracked_locked();
    }

    const IMonotonicClock& clock_;
    mutable std::mutex mutex_;
    AuthoritySnapshot snapshot_;  // Effective runtime state.
    AuthoritySnapshot published_snapshot_;  // Exact trusted publication, not mutated by failure.
    ContractStatus publication_status_ = ContractStatus::Uninitialized;
    bool initialized_ = false;
    bool overflow_halted_ = false;
    bool has_last_now_ = false;
    std::uint64_t last_now_ms_ = 0U;
    std::uint64_t highest_seen_generation_ = 0U;
    std::uint64_t highest_seen_instance_ = 0U;
    std::uint64_t current_session_seq_ = 0U;
    std::uint64_t current_revision_ = 0U;
    std::uint64_t next_request_id_ = 1U;
    std::vector<TrackedRequest> requests_;
    std::vector<TrackedCandidate> candidates_;
};

}  // namespace hagemi::settings_broker::contract
