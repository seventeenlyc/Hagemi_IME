#include "agent_consent_model.hpp"

#include <atomic>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

// Release-safe check macro: NEVER skipped by -DNDEBUG and evaluates cond exactly once.
#define REQUIRE(cond, msg)                                                      \
    do {                                                                        \
        const bool hagemi_req_ok_ = static_cast<bool>(cond);                    \
        if (!hagemi_req_ok_) {                                                  \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> "     \
                      << (msg) << "\n";                                         \
            return 1;                                                           \
        }                                                                       \
    } while (0)

namespace {

class FakeClock final : public hagemi::agent_consent::IClock {
public:
    explicit FakeClock(std::uint64_t start_ms = 1000) : now_(start_ms) {}
    std::uint64_t now_ms() const noexcept override { return now_.load(); }
    void set(std::uint64_t ms) noexcept { now_.store(ms); }
    void advance(std::uint64_t delta_ms) noexcept { now_.fetch_add(delta_ms); }
private:
    std::atomic<std::uint64_t> now_;
};

hagemi::agent_consent::ActionProposalInput make_mutation_input(
    const std::string& payload = "synthetic_action:append_note",
    std::uint64_t ttl_ms = 5000) {
    hagemi::agent_consent::ActionProposalInput in;
    in.action_kind = hagemi::agent_consent::ActionKind::ExternalMutation;
    in.context = {"sess_1", 10, "scope:notes.write", "hwnd_editor_1", 3};
    in.summary = "Append synthetic placeholder line";
    in.immutable_payload = payload;
    in.ttl_ms = ttl_ms;
    return in;
}

} // namespace

int main() {
    using namespace hagemi::agent_consent;

    // 1. QA Counterexample #1: Default OFF blocks submit/approve; ON->OFF revokes all active; re-enable never resurrects.
    {
        FakeClock clock;
        AgentConsentModel model(clock);
        REQUIRE(model.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish host");
        REQUIRE(!model.execution_enabled(), "execution defaults to OFF");

        const auto in = make_mutation_input();
        REQUIRE(model.submit_proposal(in).status == ConsentStatus::ExecutionDisabled, "default OFF blocks mutation submit");
        REQUIRE(model.approve_proposal([] { DisplayPlan p; p.proposal_id="prop_1"; return p; }(), in.context).status == ConsentStatus::ExecutionDisabled, "default OFF blocks approve");

        // ReadOnlySuggestion is still displayable while execution is OFF, with zero side effects and no token.
        ActionProposalInput ro = make_mutation_input("synthetic_read_info", 5000);
        ro.action_kind = ActionKind::ReadOnlySuggestion;
        const auto ro_res = model.submit_proposal(ro);
        REQUIRE(ro_res.status == ConsentStatus::Ok && !ro_res.display_plan.requires_consent &&
                ro_res.display_plan.immutable_payload == "synthetic_read_info", "read-only display plan ok while OFF");

        // Turn ON -> submit -> approve -> turn OFF -> turn ON: old token MUST be revoked and never resurrect.
        model.set_execution_enabled(true);
        const auto p = model.submit_proposal(in);
        REQUIRE(p.status == ConsentStatus::Ok && p.display_plan.immutable_payload == in.immutable_payload, "full payload in DisplayPlan");
        const auto a = model.approve_proposal(p.display_plan, in.context);
        REQUIRE(a.status == ConsentStatus::Ok, "approve ok while ON");

        model.set_execution_enabled(false);
        REQUIRE(model.active_count() == 0, "ON->OFF clears all active proposals");
        model.set_execution_enabled(true);
        REQUIRE(model.consume_and_authorize(a.token, in.immutable_payload, in.context).status ==
                ConsentStatus::CancelledOrRevoked, "re-enable cannot resurrect revoked token");
    }

    // 2. QA Counterexample #2: Revision/context change revokes active proposals; reverting to old context never revives.
    {
        FakeClock clock;
        AgentConsentModel model(clock);
        REQUIRE(model.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish host");
        model.set_execution_enabled(true);
        const auto in = make_mutation_input();
        REQUIRE(model.update_host_context(in.context) == ConsentStatus::Ok, "set host context ok");

        const auto p = model.submit_proposal(in);
        const auto a = model.approve_proposal(p.display_plan, in.context);
        REQUIRE(a.status == ConsentStatus::Ok, "approve ok");

        // Caller attempts consume with wrong revision -> rejected AND revoked immediately.
        ExecutionContext bad_rev = in.context;
        bad_rev.revision = 11;
        REQUIRE(model.consume_and_authorize(a.token, in.immutable_payload, bad_rev).status ==
                ConsentStatus::RevisionMismatch, "revision mismatch rejected");
        REQUIRE(model.consume_and_authorize(a.token, in.immutable_payload, in.context).status ==
                ConsentStatus::CancelledOrRevoked, "reverting to old context cannot revive revoked proposal");

        // Host updates authoritative context -> revokes active proposal permanently.
        const auto p2 = model.submit_proposal(in);
        const auto a2 = model.approve_proposal(p2.display_plan, in.context);
        REQUIRE(a2.status == ConsentStatus::Ok, "approve2 ok");
        REQUIRE(model.update_host_context(bad_rev) == ConsentStatus::Ok, "host advances revision");
        REQUIRE(model.update_host_context(in.context) == ConsentStatus::Ok, "host reverts revision");
        REQUIRE(model.consume_and_authorize(a2.token, in.immutable_payload, in.context).status ==
                ConsentStatus::CancelledOrRevoked, "host context change permanently revoked old token");
    }

    // 3. QA Counterexample #3: Cross-model token rejected; tampering token.expires_at_ms or token.context rejected.
    {
        FakeClock clock(1000);
        AgentConsentModel model_a(clock);
        AgentConsentModel model_b(clock);
        REQUIRE(model_a.update_host_context(make_mutation_input().context)==ConsentStatus::Ok &&
                model_b.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish both hosts");
        model_a.set_execution_enabled(true);
        model_b.set_execution_enabled(true);
        REQUIRE(model_a.instance_id() != 0 && model_b.instance_id() != 0 &&
                model_a.instance_id() != model_b.instance_id(), "unique non-zero instance IDs");

        const auto in = make_mutation_input();
        const auto pa = model_a.submit_proposal(in);
        const auto aa = model_a.approve_proposal(pa.display_plan, in.context);
        const auto pb = model_b.submit_proposal(in);
        const auto ab = model_b.approve_proposal(pb.display_plan, in.context);
        REQUIRE(aa.status == ConsentStatus::Ok && ab.status == ConsentStatus::Ok, "both models approved");
        REQUIRE(aa.token.instance_id != ab.token.instance_id, "tokens carry distinct instance IDs");

        // Token from A MUST be rejected by B.
        REQUIRE(model_b.consume_and_authorize(aa.token, in.immutable_payload, in.context).status ==
                ConsentStatus::TokenInvalid, "cross-model token rejected");

        // Tampering token.expires_at_ms rejected.
        ConsentToken bad_exp = aa.token;
        bad_exp.expires_at_ms += 1;
        REQUIRE(model_a.consume_and_authorize(bad_exp, in.immutable_payload, in.context).status ==
                ConsentStatus::TokenInvalid, "tampered token.expires_at_ms rejected");

        // Tampering token.context rejected (and revokes entry).
        ConsentToken bad_ctx = aa.token;
        bad_ctx.context.scope = "scope:tampered";
        REQUIRE(model_a.consume_and_authorize(bad_ctx, in.immutable_payload, in.context).status ==
                ConsentStatus::TokenInvalid, "tampered token.context rejected");
    }

    // 4. QA Counterexample #4: Overflow-safe expiry math & monotonic clock rollback revocation.
    {
        FakeClock clock(std::numeric_limits<std::uint64_t>::max() - 10);
        AgentConsentModel model(clock);
        REQUIRE(model.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish host");
        model.set_execution_enabled(true);
        const auto in = make_mutation_input("overflow_test", 1000);
        REQUIRE(model.submit_proposal(in).status == ConsentStatus::InvalidInput, "UINT64_MAX-10 + 1000 overflow rejected");

        // Clock rollback immediately revokes active proposals.
        FakeClock c2(5000);
        AgentConsentModel m2(c2);
        REQUIRE(m2.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish host");
        m2.set_execution_enabled(true);
        const auto p = m2.submit_proposal(make_mutation_input("rb_test", 5000));
        const auto a = m2.approve_proposal(p.display_plan, p.display_plan.scope == "scope:notes.write" ? make_mutation_input().context : ExecutionContext{});
        REQUIRE(a.status == ConsentStatus::Ok, "approve before rollback ok");
        c2.set(4999);
        REQUIRE(m2.consume_and_authorize(a.token, "rb_test", make_mutation_input().context).status ==
                ConsentStatus::ClockRollback, "clock rollback rejected");
        c2.set(5001);
        REQUIRE(m2.consume_and_authorize(a.token, "rb_test", make_mutation_input().context).status ==
                ConsentStatus::CancelledOrRevoked, "rollback permanently revoked old proposal");
    }

    // 5. Strict UTF-8, invisible/BiDi, whitespace-only summary, empty mutation payload, unknown kind.
    {
        FakeClock clock;
        AgentConsentModel model(clock);
        REQUIRE(model.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish host");
        model.set_execution_enabled(true);

        auto bad = make_mutation_input();
        bad.action_kind = ActionKind::Unspecified;
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::UnknownActionKind, "unknown kind rejected");

        bad = make_mutation_input("");
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::InvalidInput, "empty mutation payload rejected");

        bad = make_mutation_input("ok");
        bad.summary = "   \u3000  ";
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::InvalidInput, "whitespace-only summary rejected");

        bad = make_mutation_input("ok");
        bad.summary = std::string("bad\xF0\x80", 5);
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::InvalidInput, "invalid UTF-8 summary rejected");

        bad = make_mutation_input("abc\xE2\x80\x8B" "def");
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::InvalidInput, "ZWSP payload rejected");

        bad = make_mutation_input("ok", ConsentLimits::kMinTtlMs - 1);
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::InvalidInput, "under-min TTL rejected");

        bad = make_mutation_input("ok", ConsentLimits::kMaxTtlMs + 1);
        REQUIRE(model.submit_proposal(bad).status == ConsentStatus::InvalidInput, "over-max TTL rejected");
    }

    // 6. Happy path single-use + replay + cancel + expiry + capacity cap + byte-for-byte payload check + 8-thread race.
    {
        FakeClock clock;
        AgentConsentModel model(clock);
        REQUIRE(model.update_host_context(make_mutation_input().context)==ConsentStatus::Ok, "publish host");
        model.set_execution_enabled(true);
        std::vector<std::string> synthetic_log;

        const auto in = make_mutation_input("exact_payload_v1", 1000);
        const auto p = model.submit_proposal(in);
        const auto a = model.approve_proposal(p.display_plan, in.context);
        REQUIRE(a.status == ConsentStatus::Ok, "approve ok");

        // Tampered payload rejected byte-for-byte.
        REQUIRE(model.consume_and_authorize(a.token, "exact_payload_v2", in.context).status ==
                ConsentStatus::PlanDigestMismatch, "payload mismatch rejected");

        // Cancel & expiry.
        const auto p_c = model.submit_proposal(in);
        const auto a_c = model.approve_proposal(p_c.display_plan, in.context);
        REQUIRE(model.revoke_or_cancel(p_c.display_plan.proposal_id) == ConsentStatus::Ok, "cancel ok");
        REQUIRE(model.consume_and_authorize(a_c.token, in.immutable_payload, in.context).status ==
                ConsentStatus::CancelledOrRevoked, "cancelled rejected");

        const auto p_e = model.submit_proposal(in);
        const auto a_e = model.approve_proposal(p_e.display_plan, in.context);
        clock.advance(1000);
        REQUIRE(model.consume_and_authorize(a_e.token, in.immutable_payload, in.context).status ==
                ConsentStatus::Expired, "exact deadline expired");

        // 8-thread concurrent consume race: exactly 1 Ok, 7 AlreadyConsumed.
        const auto p_r = model.submit_proposal(in);
        const auto a_r = model.approve_proposal(p_r.display_plan, in.context);
        std::atomic<int> ok_count{0};
        std::atomic<int> replay_count{0};
        std::atomic<int> other_count{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 8; ++i) {
            threads.emplace_back([&]() {
                const auto r = model.consume_and_authorize(a_r.token, in.immutable_payload, in.context);
                if (r.status == ConsentStatus::Ok) {
                    ok_count.fetch_add(1);
                } else if (r.status == ConsentStatus::AlreadyConsumed) {
                    replay_count.fetch_add(1);
                } else {
                    other_count.fetch_add(1);
                }
            });
        }
        for (auto& t : threads) {
            t.join();
        }
        REQUIRE(ok_count.load() == 1 && replay_count.load() == 7 && other_count.load() == 0,
                "exactly one concurrent consumer succeeds");
        if (ok_count.load() == 1) {
            synthetic_log.push_back(a_r.token.proposal_id);
        }
        REQUIRE(synthetic_log.size() == 1, "exactly one virtual execution recorded");
    }

    // Independent QA: authoritative host mandatory, invalid focus permanently
    // invalidates prior tokens, exact presented plan required, model IDs distinct.
    {
        FakeClock clock;
        AgentConsentModel m(clock), b(clock);
        const auto in=make_mutation_input();
        m.set_execution_enabled(true);
        b.set_execution_enabled(true);
        REQUIRE(m.submit_proposal(in).status==ConsentStatus::NoHostContext,"missing host denies mutation");
        REQUIRE(m.update_host_context(in.context)==ConsentStatus::Ok &&
                b.update_host_context(in.context)==ConsentStatus::Ok,"valid hosts");
        auto p=m.submit_proposal(in);
        auto q=b.submit_proposal(in);
        REQUIRE(p.display_plan.proposal_id!=q.display_plan.proposal_id,"instance-qualified proposal ID");
        auto a=m.approve_proposal(p.display_plan,in.context);
        auto t=b.approve_proposal(q.display_plan,in.context);
        REQUIRE(a.status==ConsentStatus::Ok && t.status==ConsentStatus::Ok,"independent approval");
        auto forged=a.token; forged.instance_id=b.instance_id();
        REQUIRE(b.consume_and_authorize(forged,in.immutable_payload,in.context).status!=ConsentStatus::Ok,
                "changing only instance marker cannot authorize");
        REQUIRE(m.update_host_context({})==ConsentStatus::InvalidInput,"invalid context");
        REQUIRE(m.consume_and_authorize(a.token,in.immutable_payload,in.context).status!=ConsentStatus::Ok,
                "invalid host revokes old token");
        REQUIRE(m.submit_proposal(in).status==ConsentStatus::NoHostContext,"invalid host stops new proposals");
        REQUIRE(m.update_host_context(in.context)==ConsentStatus::Ok,"republish");
        p=m.submit_proposal(in);
        auto altered=p.display_plan; altered.immutable_payload="different_fixture";
        REQUIRE(m.approve_proposal(altered,in.context).status==ConsentStatus::PlanDigestMismatch,
                "changed displayed payload rejected");
        REQUIRE(m.approve_proposal(p.display_plan,in.context).status==ConsentStatus::CancelledOrRevoked,
                "bad UI plan cannot revive");
        m.invalidate_all();
        REQUIRE(m.submit_proposal(in).status==ConsentStatus::NoHostContext,"focus loss requires new host publication");
        REQUIRE(m.update_host_context(in.context)==ConsentStatus::Ok,"republish after focus");
        auto hidden=in; hidden.summary="\xcd\x8f";
        REQUIRE(m.submit_proposal(hidden).status==ConsentStatus::InvalidInput,"combining grapheme joiner rejected");
        hidden.summary="\xe3\x85\xa4";
        REQUIRE(m.submit_proposal(hidden).status==ConsentStatus::InvalidInput,"hangul filler rejected");
        for(std::size_t i=0;i<ConsentLimits::kMaxPendingProposals;++i)
            REQUIRE(m.submit_proposal(in).status==ConsentStatus::Ok,"bounded pending capacity");
        REQUIRE(m.submit_proposal(in).status==ConsentStatus::CapacityExceeded,"overflow capacity denied");
        m.invalidate_all();
        REQUIRE(m.active_count()==0,"revoke all pending");
    }
    std::cout << "test_agent_consent: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
