#pragma once

#include "app_settings/app_settings_types.hpp"
#include "broker_snapshot_types.hpp"
#include "settings_broker/contract/broker_authority_contract.hpp"
#include "settings_control/settings_control.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>

namespace hagemi::settings_broker::snapshot {

namespace as = hagemi::app_settings;
namespace cs = hagemi::config_store;
namespace sc = hagemi::settings_control;
namespace contract = hagemi::settings_broker::contract;

// The coordinator owns its ControlSession and BrokerAuthorityContract. No caller
// can inject a cached snapshot or bypass the bridge's synchronization through a
// borrowed mutable authority. Production publishes only a fresh reload of the
// real control session. All calls below are trusted, in-process operations, not
// authentication of an external transport.
class BrokerSnapshotBridge {
public:
    explicit BrokerSnapshotBridge(as::AppSettingsStore& store,
                                  const cs::IConfigStatusQuery& credentials,
                                  const contract::IMonotonicClock& clock,
                                  std::uint64_t authority_ttl_ms = BridgeLimits::kDefaultAuthorityTtlMs)
        : control_(store, credentials), clock_(clock), authority_(clock_), authority_ttl_ms_(authority_ttl_ms) {}

    BrokerSnapshotBridge(const BrokerSnapshotBridge&) = delete;
    BrokerSnapshotBridge& operator=(const BrokerSnapshotBridge&) = delete;

    // An explicit new full service token invalidates every prior request. Token
    // history is bounded and retained for this coordinator lifetime; a separate
    // process must generate a fresh token rather than reuse a boot identifier.
    BridgeResult begin_service_instance(const std::string& token) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (overflow_halted_) return fail(BridgeStatus::OverflowHalted);
        if (faulted_) return fail(BridgeStatus::ContractError);
        if (!valid_ttl()) return fail(BridgeStatus::InvalidTtl);
        if (!is_valid_service_instance_token(token)) return fail(BridgeStatus::InvalidServiceToken);
        if (token_seen(token)) return fail(BridgeStatus::ServiceTokenReused);
        if (seen_count_ >= seen_tokens_.size() ||
            next_local_instance_id_ == 0U ||
            next_local_instance_id_ == std::numeric_limits<std::uint64_t>::max()) {
            overflow_halted_ = true;
            return fail(BridgeStatus::OverflowHalted);
        }
        try {
            // Establish a control watermark before changing identity. No cached
            // control generation from an earlier binding may become fresh.
            const auto watermark = control_.snapshot().generation;
            if (watermark == std::numeric_limits<std::uint64_t>::max()) {
                overflow_halted_ = true;
                return fail(BridgeStatus::OverflowHalted);
            }
            const auto local_id = next_local_instance_id_;
            const auto result = authority_.begin_new_instance(local_id);
            if (!result.ok()) return fail(BridgeStatus::ContractError, result.status);
            std::copy(token.begin(), token.end(), current_token_.begin());
            seen_tokens_[seen_count_++] = current_token_;
            local_instance_id_ = local_id;
            ++next_local_instance_id_;
            last_control_generation_ = (std::max)(last_control_generation_, watermark);
            has_last_snapshot_ = false;
            available_ = false;
            current_result_ = BridgeResult::make(BridgeStatus::Uninitialized);
            initialized_ = true;
            return BridgeResult::make(BridgeStatus::Ok);
        } catch (...) {
            // Identity transition may have advanced before reporting success.
            // Never permit another publication under an ambiguous identity.
            faulted_ = true;
            return fail(BridgeStatus::ContractError);
        }
    }

    // The call carries the exact active token. A delayed reload from a previous
    // service connection cannot publish into the new instance.
    BridgeResult reload(const std::string& token) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto gate = check_token(token);
        if (gate != BridgeStatus::Ok) return BridgeResult::make(gate);
        try {
            return apply_snapshot_locked(control_.reload());
        } catch (...) {
            return fail(BridgeStatus::SettingsLoadFailed);
        }
    }

    // Explicit local revocation. It is not a write to disk: a later successful
    // reload of still-enabled settings may enable another, newer generation.
    void revoke_all() {
        std::lock_guard<std::mutex> lock(mutex_);
        (void)observe_authority_locked();
        try { authority_.revoke_all(); }
        catch (...) { available_ = false; current_result_ = BridgeResult::make(BridgeStatus::ContractError); }
        // A real failure remains unavailable. A reversible local revoke is
        // disabled, not an expired or failed publication.
        if (available_)
            current_result_ = BridgeResult::make(BridgeStatus::AuthorityDisabled);
    }

    bool is_effective_enabled() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return observe_authority_locked().effective_enabled;
    }

    BridgeSnapshotView current_view() const {
        std::lock_guard<std::mutex> lock(mutex_);
        BridgeSnapshotView view;
        view.initialized = initialized_;
        view.overflow_halted = overflow_halted_;
        view.faulted = faulted_;
        if (initialized_) view.service_instance_token.assign(current_token_.begin(), current_token_.end());
        view.local_instance_id = local_instance_id_;
        view.control_generation = has_last_snapshot_ ? last_control_generation_ : 0U;
        // One authoritative observation: a second clock read at the expiry
        // boundary could otherwise produce internally contradictory fields.
        view.authority = observe_authority_locked();
        view.effective_enabled = view.authority.effective_enabled;
        return view;
    }

    BridgeResult issue_request(const std::string& token, std::uint64_t session_seq,
                               std::uint64_t revision, std::uint64_t ttl_ms,
                               contract::BoundRequestId& out_id) {
        out_id = contract::BoundRequestId{};
        std::lock_guard<std::mutex> lock(mutex_);
        const auto gate = check_token(token);
        if (gate != BridgeStatus::Ok) return BridgeResult::make(gate);
        if (!available_) return unavailable_result();
        try {
            auto r = authority_.issue_request(session_seq, revision, ttl_ms, out_id);
            if (!r.ok()) {
                out_id = {};
                return translate_contract_error(r.status);
            }
            return BridgeResult::make(BridgeStatus::Ok);
        } catch (...) {
            out_id = {};
            return fail(BridgeStatus::ContractError);
        }
    }

    BridgeResult register_candidate(const std::string& token,
                                    const contract::BoundRequestId& id,
                                    const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto gate = check_token(token);
        if (gate != BridgeStatus::Ok) return BridgeResult::make(gate);
        if (!available_) return unavailable_result();
        try {
            const auto r = authority_.register_candidate(id, text);
            return r.ok() ? BridgeResult::make(BridgeStatus::Ok) : translate_contract_error(r.status);
        } catch (...) {
            return fail(BridgeStatus::ContractError);
        }
    }

    BridgeResult verify_and_consume_candidate(const std::string& token,
                                              const contract::BoundRequestId& id,
                                              std::string& out) {
        out.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        const auto gate = check_token(token);
        if (gate != BridgeStatus::Ok) return BridgeResult::make(gate);
        if (!available_) return unavailable_result();
        try {
            const auto r = authority_.verify_and_consume_candidate(id, out);
            if (!r.ok()) {
                out.clear();
                return translate_contract_error(r.status);
            }
            return BridgeResult::make(BridgeStatus::Ok);
        } catch (...) {
            out.clear();
            return fail(BridgeStatus::ContractError);
        }
    }

private:
    // Deterministic model tests can probe otherwise unreachable counter/codec
    // states through this friend. There is no production snapshot input API.
#if defined(HAGEMI_BROKER_SNAPSHOT_ENABLE_TEST_ACCESS) && HAGEMI_BROKER_SNAPSHOT_ENABLE_TEST_ACCESS
    friend struct BrokerSnapshotBridgeTestAccess;
#endif
    using Token = std::array<char, BridgeLimits::kServiceTokenHexLen>;

    bool valid_ttl() const noexcept {
        return authority_ttl_ms_ > 0U && authority_ttl_ms_ <= BridgeLimits::kMaxAuthorityTtlMs;
    }

    static bool same_token(const std::string& token, const Token& saved) noexcept {
        return token.size() == saved.size() && std::equal(token.begin(), token.end(), saved.begin());
    }

    bool token_seen(const std::string& token) const noexcept {
        for (std::size_t i = 0; i < seen_count_; ++i)
            if (same_token(token, seen_tokens_[i])) return true;
        return false;
    }

    BridgeStatus check_token(const std::string& token) const noexcept {
        if (overflow_halted_) return BridgeStatus::OverflowHalted;
        if (faulted_) return BridgeStatus::ContractError;
        if (!initialized_) return BridgeStatus::Uninitialized;
        if (!is_valid_service_instance_token(token) || !same_token(token, current_token_))
            return BridgeStatus::InvalidServiceToken;
        return BridgeStatus::Ok;
    }

    BridgeResult apply_snapshot_locked(const sc::Snapshot& snap) {
        if (snap.generation == std::numeric_limits<std::uint64_t>::max()) {
            overflow_halted_ = true;
            return fail(BridgeStatus::OverflowHalted);
        }
        if (snap.generation == 0U || snap.generation < last_control_generation_ ||
            (!has_last_snapshot_ && snap.generation == last_control_generation_))
            return fail(BridgeStatus::GenerationOutOfOrder);
        if (has_last_snapshot_ && snap.generation == last_control_generation_) {
            if (snap.ok != last_control_snapshot_.ok || snap.fallback != last_control_snapshot_.fallback ||
                snap.settings != last_control_snapshot_.settings || snap.error != last_control_snapshot_.error)
                return fail(BridgeStatus::GenerationConflict);
            // An identical replay must never renew a revoked or expired
            // authority, nor mislabel a prior rejected/disabled publication.
            // A disabled/revoked publication is still available until TTL or clock failure.
            if (available_)
                (void)observe_authority_locked();
            return current_result_;
        }
        // Stage the potentially allocating copy before changing any metadata.
        // Move assignment is guaranteed non-throwing for this snapshot type.
        static_assert(std::is_nothrow_move_assignable_v<sc::Snapshot>,
                      "control snapshot commit must not throw");
        sc::Snapshot staged = snap;
        last_control_snapshot_ = std::move(staged);
        last_control_generation_ = snap.generation;
        has_last_snapshot_ = true;
        if (!snap.ok || snap.fallback || snap.error != as::SettingsStatus::Ok)
            return fail(BridgeStatus::SettingsLoadFailed);
        // Reject explicitly enabled cloud calls before the generic settings
        // validator or non-mock gate can hide the policy-specific reason.
        if (snap.settings.cloud_calls_enabled)
            return fail(BridgeStatus::CloudCallsRejected);
        if (as::validate_settings(snap.settings) != as::SettingsStatus::Ok)
            return fail(BridgeStatus::SettingsInvalid);
        if (snap.settings.provider != as::ProviderChoice::MockLocal)
            return fail(BridgeStatus::NonMockProviderRejected);
        if (snap.settings.include_context || snap.settings.voice_input_enabled ||
            snap.settings.live_companion_enabled || snap.settings.screen_capture_enabled ||
            snap.settings.doc_capture_enabled)
            return fail(BridgeStatus::UnsupportedPermissionsRejected);

        const bool enabled = snap.settings.ai_features_enabled;
        std::uint64_t generation = 0U;
        const auto r = authority_.advance_generation(enabled, authority_ttl_ms_, generation);
        if (!r.ok()) {
            if (r.status == contract::ContractStatus::OverflowHalted) {
                overflow_halted_ = true;
                return fail(BridgeStatus::OverflowHalted, r.status);
            }
            return fail(BridgeStatus::ContractError, r.status);
        }
        available_ = true;
        current_result_ = BridgeResult::make(enabled ? BridgeStatus::Ok : BridgeStatus::AuthorityDisabled);
        return current_result_;
    }

    // A single observation of the same clock used by the contract. This keeps
    // expiry and clock failure distinguishable without reading the clock twice.
    class ObservedClock final : public contract::IMonotonicClock {
    public:
        explicit ObservedClock(const contract::IMonotonicClock& source) noexcept
            : source_(source) {}

        std::uint64_t now_ms() const noexcept override {
            const auto now = source_.now_ms();
            anomaly_ = now == 0U || now < last_valid_;
            if (!anomaly_) last_valid_ = now;
            return now;
        }

        bool anomaly() const noexcept { return anomaly_; }

    private:
        const contract::IMonotonicClock& source_;
        mutable std::uint64_t last_valid_ = 0U;
        mutable bool anomaly_ = false;
    };

    contract::AuthoritySnapshot observe_authority_locked() const {
        contract::AuthoritySnapshot view{};
        try {
            view = authority_.current_snapshot();
        } catch (...) {
            available_ = false;
            current_result_ = BridgeResult::make(BridgeStatus::ContractError);
            try { authority_.revoke_all(); } catch (...) {}
            view.broker_instance_id = local_instance_id_;
            return view;
        }
        if (available_ && !view.available) {
            available_ = false;
            current_result_ = clock_.anomaly()
                ? BridgeResult::make(BridgeStatus::ContractError, contract::ContractStatus::ClockAnomaly)
                : BridgeResult::make(BridgeStatus::SnapshotExpired, contract::ContractStatus::SnapshotExpired);
        }
        // The bridge exclusively owns the contract and its gates. Its local
        // publication state closes both the view and request APIs on failure
        // even though the base contract's revoke_all only clears effective
        // authorization, not availability. Retain identity/generation for
        // diagnostics without implying that an old TTL remains usable.
        if (!initialized_ || !available_ || overflow_halted_ || faulted_) {
            view.available = false;
            view.effective_enabled = false;
            view.expires_at_ms = 0U;
        }
        return view;
    }

    BridgeResult unavailable_result() const noexcept {
        return BridgeResult::make(BridgeStatus::ContractError, contract::ContractStatus::AuthorityUnavailable);
    }

    BridgeResult translate_contract_error(contract::ContractStatus status) {
        if (status == contract::ContractStatus::OverflowHalted) {
            overflow_halted_ = true;
            return fail(BridgeStatus::OverflowHalted, status);
        }
        if (status == contract::ContractStatus::ClockAnomaly ||
            status == contract::ContractStatus::AuthorityUnavailable)
            return fail(BridgeStatus::ContractError, status);
        if (status == contract::ContractStatus::SnapshotExpired)
            return fail(BridgeStatus::SnapshotExpired, status);
        return BridgeResult::make(BridgeStatus::ContractError, status);
    }

    BridgeResult fail(BridgeStatus status,
                      contract::ContractStatus detail = contract::ContractStatus::Ok) {
        available_ = false;
        current_result_ = BridgeResult::make(status, detail);
        authority_.revoke_all();
        return current_result_;
    }

    // Single ownership prevents direct mutable-contract or control-snapshot
    // access from outside the coordinator.
    sc::ControlSession control_;
    ObservedClock clock_;
    mutable contract::BrokerAuthorityContract authority_;
    const std::uint64_t authority_ttl_ms_;
    mutable std::mutex mutex_;
    bool initialized_ = false;
    bool overflow_halted_ = false;
    bool faulted_ = false;
    bool has_last_snapshot_ = false;
    mutable bool available_ = false;
    mutable BridgeResult current_result_ = BridgeResult::make(BridgeStatus::Uninitialized);
    Token current_token_{};
    std::array<Token, BridgeLimits::kMaxRememberedTokens> seen_tokens_{};
    std::size_t seen_count_ = 0U;
    std::uint64_t local_instance_id_ = 0U;
    std::uint64_t next_local_instance_id_ = 1U;
    std::uint64_t last_control_generation_ = 0U;
    sc::Snapshot last_control_snapshot_{};
};

}  // namespace hagemi::settings_broker::snapshot
