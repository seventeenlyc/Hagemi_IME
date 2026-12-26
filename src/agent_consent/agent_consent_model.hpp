#pragma once

#include "agent_consent_types.hpp"

#include <atomic>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>

namespace hagemi::agent_consent {

// Thread-safe, pure in-memory, deterministic one-time consent state machine.
// - NOT a cross-process or standalone cryptographic authorization mechanism; the trusted host
//   must enforce execution using its current authoritative context and the exact immutable plan.
// - Execution defaults to OFF (fail-closed): approve_proposal() refuses while disabled, and
//   disabling execution immediately revokes ALL active Pending/Approved proposals (never resurrected).
// - Trusted host maintains current ExecutionContext via update_host_context() / invalidate_all();
//   any change in session/revision/scope/focus/permission_epoch revokes ALL active proposals so
//   rolling back to an old context snapshot cannot revive stale plans or tokens.
// - Every model instance has a unique non-zero instance_id; tokens bind all fields and verify
//   full immutable payload byte-for-byte (FNV-1a digest is display reference only).
class AgentConsentModel {
public:
    explicit AgentConsentModel(const IClock& clock)
        : clock_(clock), instance_id_(allocate_instance_id()) {}

    AgentConsentModel(const AgentConsentModel&) = delete;
    AgentConsentModel& operator=(const AgentConsentModel&) = delete;

    std::uint64_t instance_id() const noexcept { return instance_id_; }

    // Default OFF. Turning execution from ON -> OFF immediately revokes all active proposals.
    void set_execution_enabled(bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool was_enabled = execution_enabled_;
        execution_enabled_ = enabled && instance_id_ != 0;
        if (was_enabled && !execution_enabled_) {
            revoke_all_active_locked();
        }
    }

    bool execution_enabled() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return execution_enabled_;
    }

    // Trusted host entry point to publish authoritative current context.
    // Any context change immediately revokes all active proposals so old snapshots cannot be reused.
    ConsentStatus update_host_context(const ExecutionContext& new_ctx) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!is_valid_context(new_ctx)) {
            has_host_context_ = false;
            revoke_all_active_locked();
            return ConsentStatus::InvalidInput;
        }
        if (!has_host_context_ || current_context_ != new_ctx) {
            has_host_context_ = false;
            revoke_all_active_locked();
            current_context_ = new_ctx;
            has_host_context_ = true;
        }
        return ConsentStatus::Ok;
    }

    // Explicitly invalidates all active proposals (e.g., focus loss, cancel-all, shutdown).
    void invalidate_all() {
        std::lock_guard<std::mutex> lock(mutex_);
        has_host_context_ = false;
        revoke_all_active_locked();
    }

    std::size_t active_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_.size();
    }

    // Submits a proposal and returns a safe DisplayPlan containing the exact immutable payload.
    // Zero side effects. ReadOnlySuggestion can be submitted for display even while execution is OFF.
    ProposalResult submit_proposal(const ActionProposalInput& input) {
        ProposalResult res;
        if (input.action_kind != ActionKind::ReadOnlySuggestion &&
            input.action_kind != ActionKind::ExternalMutation) {
            res.status = ConsentStatus::UnknownActionKind;
            return res;
        }
        const bool is_mutation = (input.action_kind == ActionKind::ExternalMutation);
        if (!is_valid_context(input.context) ||
            !is_strict_utf8_text(input.summary, ConsentLimits::kMaxSummaryLen, false, true) ||
            !is_strict_utf8_text(input.immutable_payload, ConsentLimits::kMaxPayloadLen, !is_mutation, is_mutation) ||
            input.ttl_ms < ConsentLimits::kMinTtlMs ||
            input.ttl_ms > ConsentLimits::kMaxTtlMs) {
            res.status = ConsentStatus::InvalidInput;
            return res;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (is_mutation && !execution_enabled_) {
            res.status = ConsentStatus::ExecutionDisabled;
            return res;
        }
        if (!has_host_context_ || instance_id_ == 0) {
            res.status = ConsentStatus::NoHostContext;
            return res;
        }
        {
            const ConsentStatus ctx_err = check_context_match(current_context_, input.context);
            if (ctx_err != ConsentStatus::Ok) {
                res.status = ctx_err;
                return res;
            }
        }

        std::uint64_t now = 0;
        const ConsentStatus clk_err = read_clock_and_sweep_locked(now);
        if (clk_err != ConsentStatus::Ok) {
            res.status = clk_err;
            return res;
        }

        // Overflow-safe expiry computation (no signed cast, no wraparound).
        if (input.ttl_ms > std::numeric_limits<std::uint64_t>::max() - now) {
            res.status = ConsentStatus::InvalidInput;
            return res;
        }
        const std::uint64_t expires_at = now + input.ttl_ms;

        if (active_.size() >= ConsentLimits::kMaxPendingProposals) {
            res.status = ConsentStatus::CapacityExceeded;
            return res;
        }
        if (proposal_seq_ == std::numeric_limits<std::uint64_t>::max()) {
            res.status = ConsentStatus::CapacityExceeded;
            return res;
        }

        const std::uint64_t id_num = ++proposal_seq_;
        const std::string pid = "prop_" + std::to_string(instance_id_) + "_" + std::to_string(id_num);
        const std::string digest = compute_plan_digest_hex(
            input.action_kind, input.context, input.summary, input.immutable_payload);

        ProposalRecord rec;
        rec.proposal_id = pid;
        rec.action_kind = input.action_kind;
        rec.context = input.context;
        rec.summary = input.summary;
        rec.immutable_payload = input.immutable_payload;
        rec.payload_digest_hex = digest;
        rec.expires_at_ms = expires_at;
        rec.state = ProposalState::Pending;

        res.display_plan.instance_id = instance_id_;
        res.display_plan.context = rec.context;
        res.display_plan.proposal_id = rec.proposal_id;
        res.display_plan.action_kind = rec.action_kind;
        res.display_plan.requires_consent = is_mutation;
        res.display_plan.summary = rec.summary;
        res.display_plan.immutable_payload = rec.immutable_payload;
        res.display_plan.payload_digest_hex = rec.payload_digest_hex;
        res.display_plan.scope = rec.context.scope;
        res.display_plan.expires_at_ms = rec.expires_at_ms;
        res.status = ConsentStatus::Ok;

        active_.emplace(pid, std::move(rec));
        return res;
    }

    // Trusted host entry point called ONLY after genuine user confirmation of DisplayPlan.
    // Refuses while execution is disabled; binds issued token to this model instance_id and all fields.
    ApprovalResult approve_proposal(const DisplayPlan& shown, const ExecutionContext& ctx) {
        ApprovalResult res;
        const auto& proposal_id = shown.proposal_id;
        if (!is_safe_bounded_ascii_id(proposal_id, ConsentLimits::kMaxIdLen) || !is_valid_context(ctx)) {
            res.status = ConsentStatus::InvalidInput;
            return res;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (!execution_enabled_) {
            res.status = ConsentStatus::ExecutionDisabled;
            return res;
        }

        std::uint64_t now = 0;
        const ConsentStatus clk_err = read_clock_and_sweep_locked(now);
        if (clk_err != ConsentStatus::Ok) {
            res.status = clk_err;
            return res;
        }

        auto it = active_.find(proposal_id);
        if (it == active_.end()) {
            res.status = lookup_terminal_status_locked(proposal_id);
            return res;
        }

        ProposalRecord& rec = it->second;
        if (rec.action_kind != ActionKind::ExternalMutation) {
            res.status = ConsentStatus::InvalidStateTransition;
            return res;
        }
        if (rec.state == ProposalState::Approved) {
            res.status = ConsentStatus::AlreadyApproved;
            return res;
        }
        if (rec.state != ProposalState::Pending) {
            res.status = ConsentStatus::InvalidStateTransition;
            return res;
        }
        if (!has_host_context_) {
            revoke_one_locked(it);
            res.status = ConsentStatus::NoHostContext;
            return res;
        }
        {
            const ConsentStatus host_err = check_context_match(current_context_, ctx);
            if (host_err != ConsentStatus::Ok) {
                revoke_all_active_locked();
                res.status = host_err;
                return res;
            }
        }
        const ConsentStatus ctx_err = check_context_match(rec.context, ctx);
        if (ctx_err != ConsentStatus::Ok) {
            revoke_one_locked(it);
            res.status = ctx_err;
            return res;
        }
        if (shown.instance_id != instance_id_ || shown.context != rec.context ||
            shown.action_kind != rec.action_kind || !shown.requires_consent ||
            shown.summary != rec.summary || shown.scope != rec.context.scope ||
            shown.immutable_payload != rec.immutable_payload ||
            shown.payload_digest_hex != rec.payload_digest_hex ||
            shown.expires_at_ms != rec.expires_at_ms) {
            res.status = ConsentStatus::PlanDigestMismatch;
            revoke_one_locked(it);
            return res;
        }
        if (token_seq_ == std::numeric_limits<std::uint64_t>::max()) {
            res.status = ConsentStatus::CapacityExceeded;
            return res;
        }

        const std::string tok_id = "tok_" + std::to_string(instance_id_) + "_" + std::to_string(++token_seq_);
        if (tok_id.size() > ConsentLimits::kMaxTokenIdLen) {
            res.status = ConsentStatus::InvalidInput;
            return res;
        }

        rec.state = ProposalState::Approved;
        rec.issued_token_id = tok_id;

        res.status = ConsentStatus::Ok;
        res.token.instance_id = instance_id_;
        res.token.token_id = rec.issued_token_id;
        res.token.proposal_id = rec.proposal_id;
        res.token.action_kind = rec.action_kind;
        res.token.context = rec.context;
        res.token.summary = rec.summary;
        res.token.payload_digest_hex = rec.payload_digest_hex;
        res.token.expires_at_ms = rec.expires_at_ms;
        return res;
    }

    // Cancels or revokes a Pending or Approved proposal immediately.
    ConsentStatus revoke_or_cancel(const std::string& proposal_id) {
        if (!is_safe_bounded_ascii_id(proposal_id, ConsentLimits::kMaxIdLen)) {
            return ConsentStatus::InvalidInput;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t now = 0;
        const ConsentStatus clk_err = read_clock_and_sweep_locked(now);
        if (clk_err != ConsentStatus::Ok) {
            return clk_err;
        }

        auto it = active_.find(proposal_id);
        if (it == active_.end()) {
            return lookup_terminal_status_locked(proposal_id);
        }

        revoke_one_locked(it);
        return ConsentStatus::Ok;
    }

    // Atomically verifies ALL token fields, current host context, expiry, and full payload byte-for-byte.
    // Returns ConsentStatus::Ok at most ONCE per proposal; does NOT execute any external tool.
    AuthResult consume_and_authorize(const ConsentToken& token,
                                     const std::string& actual_payload,
                                     const ExecutionContext& ctx) {
        AuthResult res;
        if (token.instance_id == 0 ||
            !is_safe_bounded_ascii_id(token.proposal_id, ConsentLimits::kMaxIdLen) ||
            !is_safe_bounded_ascii_id(token.token_id, ConsentLimits::kMaxTokenIdLen) ||
            !is_valid_context(ctx) ||
            !is_valid_context(token.context) ||
            token.payload_digest_hex.size() != 16 ||
            !is_strict_utf8_text(token.summary, ConsentLimits::kMaxSummaryLen, false, true) ||
            !is_strict_utf8_text(actual_payload, ConsentLimits::kMaxPayloadLen, false, true)) {
            res.status = ConsentStatus::InvalidInput;
            return res;
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (!execution_enabled_) {
            res.status = ConsentStatus::ExecutionDisabled;
            return res;
        }

        std::uint64_t now = 0;
        const ConsentStatus clk_err = read_clock_and_sweep_locked(now);
        if (clk_err != ConsentStatus::Ok) {
            res.status = clk_err;
            return res;
        }

        // Cross-instance token rejection.
        if (token.instance_id != instance_id_) {
            res.status = ConsentStatus::TokenInvalid;
            return res;
        }

        auto it = active_.find(token.proposal_id);
        if (it == active_.end()) {
            res.status = lookup_terminal_status_locked(token.proposal_id);
            return res;
        }

        ProposalRecord& rec = it->second;
        if (rec.state != ProposalState::Approved) {
            res.status = ConsentStatus::InvalidStateTransition;
            return res;
        }
        if (!constant_time_equal_str(rec.issued_token_id, token.token_id) ||
            token.action_kind != rec.action_kind ||
            token.expires_at_ms != rec.expires_at_ms ||
            !constant_time_equal_str(token.summary, rec.summary) ||
            !constant_time_equal_str(token.payload_digest_hex, rec.payload_digest_hex)) {
            res.status = ConsentStatus::TokenInvalid;
            return res;
        }

        // Require authoritative host context and caller-supplied context.
        // Any mismatch immediately revokes the entry so reverting to an old snapshot cannot reuse it.
        if (!has_host_context_) {
            revoke_one_locked(it);
            res.status = ConsentStatus::NoHostContext;
            return res;
        }
        {
            const ConsentStatus host_err = check_context_match(current_context_, ctx);
            if (host_err != ConsentStatus::Ok) {
                revoke_one_locked(it);
                res.status = host_err;
                return res;
            }
        }
        const ConsentStatus tok_ctx_err = check_context_match(rec.context, token.context);
        if (tok_ctx_err != ConsentStatus::Ok) {
            revoke_one_locked(it);
            res.status = ConsentStatus::TokenInvalid;
            return res;
        }
        const ConsentStatus ctx_err = check_context_match(rec.context, ctx);
        if (ctx_err != ConsentStatus::Ok) {
            revoke_one_locked(it);
            res.status = ctx_err;
            return res;
        }

        // Authoritative byte-for-byte comparison of full immutable payload (NOT hash-only).
        if (!constant_time_equal_str(rec.immutable_payload, actual_payload)) {
            res.status = ConsentStatus::PlanDigestMismatch;
            return res;
        }

        // Single-use atomic transition: Approved -> Consumed.
        res.status = ConsentStatus::Ok;
        res.proposal_id = rec.proposal_id;
        res.authorized_payload = rec.immutable_payload;
        res.authorized_payload_digest_hex = rec.payload_digest_hex;

        const std::string consumed_id = rec.proposal_id;
        active_.erase(it);
        record_terminal_locked(consumed_id, ProposalState::Consumed);
        return res;
    }

private:
    struct ProposalRecord {
        std::string proposal_id;
        ActionKind action_kind = ActionKind::Unspecified;
        ExecutionContext context;
        std::string summary;
        std::string immutable_payload;
        std::string payload_digest_hex;
        std::uint64_t expires_at_ms = 0;
        ProposalState state = ProposalState::Pending;
        std::string issued_token_id;
    };

    static std::uint64_t allocate_instance_id() noexcept {
        static std::atomic<std::uint64_t> next_id{1};
        auto id = next_id.load(std::memory_order_relaxed);
        while (id != std::numeric_limits<std::uint64_t>::max()) {
            if (next_id.compare_exchange_weak(id, id+1, std::memory_order_relaxed))
                return id;
        }
        return 0; // Exhaustion: permanently refuse new authorizations.
    }

    static ConsentStatus check_context_match(const ExecutionContext& expected,
                                             const ExecutionContext& actual) {
        if (expected.session_id != actual.session_id) return ConsentStatus::SessionMismatch;
        if (expected.revision != actual.revision) return ConsentStatus::RevisionMismatch;
        if (expected.scope != actual.scope) return ConsentStatus::ScopeMismatch;
        if (expected.focus_id != actual.focus_id) return ConsentStatus::FocusChanged;
        if (expected.permission_epoch != actual.permission_epoch) return ConsentStatus::PermissionChanged;
        return ConsentStatus::Ok;
    }

    ConsentStatus read_clock_and_sweep_locked(std::uint64_t& out_now) {
        const std::uint64_t now = clock_.now_ms();
        if (clock_initialized_ && now < last_now_ms_) {
            // Clock rolled back: immediately revoke all active proposals and fail closed.
            revoke_all_active_locked();
            return ConsentStatus::ClockRollback;
        }
        clock_initialized_ = true;
        last_now_ms_ = now;
        for (auto it = active_.begin(); it != active_.end();) {
            if (now >= it->second.expires_at_ms) {
                record_terminal_locked(it->first, ProposalState::Expired);
                it = active_.erase(it);
            } else {
                ++it;
            }
        }
        out_now = now;
        return ConsentStatus::Ok;
    }

    void revoke_one_locked(std::unordered_map<std::string, ProposalRecord>::iterator it) {
        const std::string pid = it->first;
        active_.erase(it);
        record_terminal_locked(pid, ProposalState::CancelledOrRevoked);
    }

    void revoke_all_active_locked() {
        // Revoke before writing diagnostic tombstones: even allocation failure
        // cannot leave an active item eligible for execution.
        decltype(active_) revoked;
        active_.swap(revoked);
        for (const auto& kv : revoked) {
            record_terminal_locked(kv.first, ProposalState::CancelledOrRevoked);
        }
    }

    void record_terminal_locked(const std::string& proposal_id, ProposalState state) {
        if (terminal_.find(proposal_id) != terminal_.end()) {
            terminal_[proposal_id] = state;
            return;
        }
        if (terminal_order_.size() >= ConsentLimits::kMaxRetainedTerminal) {
            const std::string oldest = terminal_order_.front();
            terminal_order_.pop_front();
            terminal_.erase(oldest);
        }
        terminal_order_.push_back(proposal_id);
        terminal_[proposal_id] = state;
    }

    ConsentStatus lookup_terminal_status_locked(const std::string& proposal_id) const {
        auto it = terminal_.find(proposal_id);
        if (it == terminal_.end()) {
            return ConsentStatus::NotFound;
        }
        switch (it->second) {
            case ProposalState::Consumed: return ConsentStatus::AlreadyConsumed;
            case ProposalState::CancelledOrRevoked: return ConsentStatus::CancelledOrRevoked;
            case ProposalState::Expired: return ConsentStatus::Expired;
            default: return ConsentStatus::InvalidStateTransition;
        }
    }

    const IClock& clock_;
    const std::uint64_t instance_id_;
    mutable std::mutex mutex_;
    bool execution_enabled_ = false; // Fail-closed default OFF
    bool clock_initialized_ = false;
    std::uint64_t last_now_ms_ = 0;
    bool has_host_context_ = false;
    ExecutionContext current_context_;
    std::uint64_t proposal_seq_ = 0;
    std::uint64_t token_seq_ = 0;
    std::unordered_map<std::string, ProposalRecord> active_;
    std::unordered_map<std::string, ProposalState> terminal_;
    std::deque<std::string> terminal_order_;
};

} // namespace hagemi::agent_consent
