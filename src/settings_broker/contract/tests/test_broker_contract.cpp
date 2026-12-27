#include "broker_authority_contract.hpp"

#include <atomic>
#include <thread>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

// Release-safe assertion macro (never skipped under -DNDEBUG).
#define REQUIRE(cond)                                                              \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "REQUIRE FAILED at line " << __LINE__ << ": " #cond "\n"; \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

namespace {

using namespace hagemi::settings_broker::contract;

class FakeClock final : public IMonotonicClock {
public:
    std::uint64_t ms = 1000U;
    std::uint64_t now_ms() const noexcept override { return ms; }
    void set(std::uint64_t v) noexcept { ms = v; }
    void advance(std::uint64_t d) noexcept { ms += d; }
};

void test_valid_snapshot_and_atomic_consume() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);

    // Uninitialized is fail-closed OFF.
    REQUIRE(!contract.is_effective_enabled());

    REQUIRE(contract.begin_new_instance(100U).ok());
    AuthoritySnapshot snap;
    snap.broker_instance_id = 100U;
    snap.config_generation = 1U;
    snap.effective_enabled = true;
    snap.available = true;
    snap.expires_at_ms = 5000U;
    REQUIRE(contract.update_snapshot(snap).ok());
    REQUIRE(contract.is_effective_enabled());

    BoundRequestId req;
    REQUIRE(contract.issue_request(10U, 1U, 2000U, req).ok());
    REQUIRE(req.broker_instance_id == 100U);
    REQUIRE(req.config_generation == 1U);
    REQUIRE(req.session_seq == 10U);
    REQUIRE(req.revision == 1U);
    REQUIRE(req.request_id == 1U);

    REQUIRE(contract.register_candidate(req, "候选文本").ok());

    std::string out;
    REQUIRE(contract.verify_and_consume_candidate(req, out).ok());
    REQUIRE(out == "候选文本");

    // Double consumption strictly rejected with empty output.
    std::string dup = "sentinel";
    REQUIRE(!contract.verify_and_consume_candidate(req, dup).ok());
    REQUIRE(dup.empty());
}

void test_out_of_order_and_expired_requests_rejected() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);
    REQUIRE(contract.begin_new_instance(1U).ok());

    AuthoritySnapshot s1{1U, 2U, true, true, 10000U};
    REQUIRE(contract.update_snapshot(s1).ok());

    // Older generation rejected and fails closed.
    AuthoritySnapshot older{1U, 1U, true, true, 10000U};
    REQUIRE(contract.update_snapshot(older).status == ContractStatus::GenerationOutOfOrder);
    REQUIRE(!contract.is_effective_enabled());

    // Re-publish gen 3, issue short-TTL request, advance past request expiry.
    AuthoritySnapshot s3{1U, 3U, true, true, 10000U};
    REQUIRE(contract.update_snapshot(s3).ok());
    BoundRequestId r1;
    REQUIRE(contract.issue_request(1U, 1U, 500U, r1).ok());
    REQUIRE(contract.register_candidate(r1, "short_ttl").ok());
    clock.advance(500U);
    std::string out = "sentinel";
    REQUIRE(contract.verify_and_consume_candidate(r1, out).status == ContractStatus::RequestExpired);
    REQUIRE(out.empty());
}

void test_same_generation_conflict_fails_closed() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);
    REQUIRE(contract.begin_new_instance(7U).ok());

    AuthoritySnapshot s1{7U, 1U, true, true, 5000U};
    REQUIRE(contract.update_snapshot(s1).ok());

    // Idempotent replay succeeds.
    REQUIRE(contract.update_snapshot(s1).ok());

    // Conflicting snapshot at same generation fails closed.
    AuthoritySnapshot conflict = s1;
    conflict.effective_enabled = false;
    REQUIRE(contract.update_snapshot(conflict).status == ContractStatus::GenerationConflict);
    REQUIRE(!contract.is_effective_enabled());
}

void test_new_instance_invalidates_old_state() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);
    REQUIRE(contract.begin_new_instance(10U).ok());
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{10U, 1U, true, true, 5000U}).ok());

    BoundRequestId old_req;
    REQUIRE(contract.issue_request(1U, 1U, 2000U, old_req).ok());
    REQUIRE(contract.register_candidate(old_req, "old_cand").ok());

    // Start new instance 20: all prior state/requests/candidates must be invalidated.
    REQUIRE(contract.begin_new_instance(20U).ok());
    REQUIRE(!contract.is_effective_enabled());
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{20U, 1U, true, true, 5000U}).ok());

    std::string out = "sentinel";
    REQUIRE(contract.verify_and_consume_candidate(old_req, out).status ==
            ContractStatus::InstanceMismatch);
    REQUIRE(out.empty());
}

void test_expiry_and_clock_rollback_fail_closed() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);
    REQUIRE(contract.begin_new_instance(5U).ok());
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{5U, 1U, true, true, 2000U}).ok());

    // Advance past snapshot expiry.
    clock.set(2000U);
    REQUIRE(!contract.is_effective_enabled());

    // Re-enable at gen 2, then simulate clock rollback.
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{5U, 2U, true, true, 5000U}).ok());
    REQUIRE(contract.is_effective_enabled());
    clock.set(1500U);
    REQUIRE(!contract.is_effective_enabled());

    // Zero clock value is also anomalous.
    clock.set(0U);
    REQUIRE(!contract.is_effective_enabled());
}

void test_revoke_invalidates_requests_and_candidates() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);
    REQUIRE(contract.begin_new_instance(3U).ok());
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{3U, 1U, true, true, 5000U}).ok());

    BoundRequestId req;
    REQUIRE(contract.issue_request(1U, 1U, 2000U, req).ok());
    REQUIRE(contract.register_candidate(req, "to_revoke").ok());

    contract.revoke_all();
    REQUIRE(!contract.is_effective_enabled());

    std::string out = "sentinel";
    REQUIRE(!contract.verify_and_consume_candidate(req, out).ok());
    REQUIRE(out.empty());

    // Re-publishing a new generation must NOT resurrect the revoked request.
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{3U, 2U, true, true, 5000U}).ok());
    out = "sentinel";
    REQUIRE(contract.verify_and_consume_candidate(req, out).status ==
            ContractStatus::GenerationMismatch);
    REQUIRE(out.empty());
}

void test_overflow_halts_instead_of_wrapping() {
    FakeClock clock;
    BrokerAuthorityContract contract(clock);
    REQUIRE(contract.begin_new_instance(9U).ok());

    const std::uint64_t max_u64 = std::numeric_limits<std::uint64_t>::max();
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{9U, max_u64, true, true, 5000U}).ok());

    std::uint64_t new_gen = 123U;
    REQUIRE(contract.advance_generation(true, 1000U, new_gen).status ==
            ContractStatus::OverflowHalted);
    REQUIRE(new_gen == 0U);
    REQUIRE(!contract.is_effective_enabled());

    // Even after a valid-looking update_snapshot on the same instance, overflow stays halted.
    REQUIRE(contract.update_snapshot(AuthoritySnapshot{9U, max_u64, true, true, 5000U}).status ==
            ContractStatus::OverflowHalted);
    REQUIRE(!contract.is_effective_enabled());

    // TTL overflow protection.
    REQUIRE(contract.begin_new_instance(11U).ok());
    REQUIRE(contract.advance_generation(true, max_u64, new_gen).status ==
            ContractStatus::OverflowHalted);
    REQUIRE(new_gen == 0U);
    REQUIRE(!contract.is_effective_enabled());
}


void test_instance_aba_and_latest_request_gate() {
    FakeClock clock;
    BrokerAuthorityContract c(clock);
    REQUIRE(c.begin_new_instance(1).ok());
    REQUIRE(c.update_snapshot({1,1,true,true,5000}).ok());
    BoundRequestId old,now;
    REQUIRE(c.issue_request(1,1,1000,old).ok());
    REQUIRE(c.begin_new_instance(2).ok());
    REQUIRE(c.update_snapshot({2,1,true,true,5000}).ok());
    REQUIRE(!c.begin_new_instance(1).ok());
    REQUIRE(!c.is_effective_enabled());
    REQUIRE(c.begin_new_instance(3).ok());
    REQUIRE(c.update_snapshot({3,1,true,true,5000}).ok());
    REQUIRE(c.issue_request(1,1,1000,now).ok());
    REQUIRE(old!=now);
    REQUIRE(!c.register_candidate(old,"late ABA").ok());
    REQUIRE(c.register_candidate(now,"revision1").ok());
    BoundRequestId newer;
    REQUIRE(c.issue_request(1,2,1000,newer).ok());
    std::string out="sentinel";
    REQUIRE(!c.verify_and_consume_candidate(now,out).ok());
    REQUIRE(out.empty());
    BoundRequestId rejected;
    REQUIRE(!c.issue_request(1,1,1000,rejected).ok());
    REQUIRE(c.register_candidate(newer,"revision2").ok());
    REQUIRE(!c.register_candidate(newer,"conflict").ok());
    REQUIRE(c.verify_and_consume_candidate(newer,out).ok());
    REQUIRE(out=="revision2");
    REQUIRE(c.issue_request(2,1,1000,now).ok());
    REQUIRE(!c.issue_request(1,99,1000,rejected).ok());
}

void test_current_snapshot_expiry_and_ttl_limit() {
    FakeClock clock;
    BrokerAuthorityContract c(clock);
    REQUIRE(c.begin_new_instance(10).ok());
    REQUIRE(c.update_snapshot({10,1,true,true,2000}).ok());
    clock.set(2000);
    REQUIRE(!c.current_snapshot().effective_enabled);
    REQUIRE(!c.current_snapshot().available);
    REQUIRE(!c.update_snapshot({10,2,true,true,2000+ContractLimits::kMaxAuthorityTtlMs+1}).ok());
    REQUIRE(!c.current_snapshot().effective_enabled);
    REQUIRE(!c.update_snapshot({10,2,true,true,3000}).ok());
    REQUIRE(c.update_snapshot({10,3,true,true,3000}).ok());
    std::uint64_t generation=0;
    REQUIRE(c.advance_generation(true,std::numeric_limits<std::uint64_t>::max(),generation).status==
            ContractStatus::OverflowHalted);
    REQUIRE(c.update_snapshot({10,4,true,true,3000}).status==ContractStatus::OverflowHalted);
}

void test_publication_identity_survives_revocation_fault_and_expiry() {
    FakeClock clock;
    BrokerAuthorityContract c(clock);
    REQUIRE(c.begin_new_instance(1).ok());
    AuthoritySnapshot s{1,1,true,true,5000};
    REQUIRE(c.update_snapshot(s).ok());
    c.revoke_all();
    REQUIRE(c.update_snapshot(s).status == ContractStatus::AuthorityDisabled);
    auto mutated = s;
    mutated.effective_enabled = false;
    REQUIRE(c.update_snapshot(mutated).status == ContractStatus::GenerationConflict);
    REQUIRE(c.update_snapshot(s).status == ContractStatus::AuthorityUnavailable);
    REQUIRE(!c.current_snapshot().effective_enabled);
    s.config_generation = 2;
    REQUIRE(c.update_snapshot(s).ok());
    clock.set(5000);
    REQUIRE(!c.is_effective_enabled());
    REQUIRE(c.update_snapshot(s).status == ContractStatus::SnapshotExpired);
    auto conflict = s;
    conflict.available = false;
    REQUIRE(c.update_snapshot(conflict).status == ContractStatus::GenerationConflict);
    s.config_generation = 3;
    s.expires_at_ms = 7000;
    REQUIRE(c.update_snapshot(s).ok());
    c.revoke_all();
    REQUIRE(c.update_snapshot(s).status == ContractStatus::AuthorityDisabled);
    REQUIRE(!c.is_effective_enabled());
}

void test_rejected_publication_cannot_be_replayed_to_recover() {
    FakeClock clock;
    BrokerAuthorityContract c(clock);
    REQUIRE(c.begin_new_instance(1).ok());
    AuthoritySnapshot s{1,1,true,true,11001};
    REQUIRE(c.update_snapshot(s).status == ContractStatus::InvalidInput);
    clock.advance(1);
    REQUIRE(c.update_snapshot(s).status == ContractStatus::InvalidInput);
    REQUIRE(!c.is_effective_enabled());
    s.config_generation = 2;
    REQUIRE(c.update_snapshot(s).ok());
    std::uint64_t gen = 0;
    REQUIRE(c.advance_generation(true, 1000, gen).ok());
    auto published = c.current_snapshot();
    REQUIRE(gen == 3);
    c.revoke_all();
    REQUIRE(c.update_snapshot(published).status == ContractStatus::AuthorityDisabled);
    REQUIRE(!c.is_effective_enabled());
}

void test_invalid_request_ttl_does_not_halt_authority() {
    FakeClock clock;
    clock.set(std::numeric_limits<std::uint64_t>::max()-500);
    BrokerAuthorityContract c(clock);
    REQUIRE(c.begin_new_instance(1).ok());
    REQUIRE(c.update_snapshot({1,1,true,true,clock.ms+400}).ok());
    BoundRequestId req;
    REQUIRE(c.issue_request(1,1,std::numeric_limits<std::uint64_t>::max(),req).status ==
            ContractStatus::InvalidInput);
    REQUIRE(!req.is_well_formed());
    REQUIRE(c.is_effective_enabled());
    REQUIRE(c.issue_request(1,1,100,req).ok());
}

void test_concurrent_consume_exactly_once() {
    FakeClock clock;
    BrokerAuthorityContract c(clock);
    REQUIRE(c.begin_new_instance(1).ok());
    REQUIRE(c.update_snapshot({1,1,true,true,5000}).ok());
    BoundRequestId id;
    REQUIRE(c.issue_request(1,1,1000,id).ok());
    REQUIRE(c.register_candidate(id,"candidate").ok());
    std::atomic<unsigned> wins{0};
    std::atomic<unsigned> failures_with_text{0};
    auto consume=[&] {
        std::string out="sentinel";
        if(c.verify_and_consume_candidate(id,out).ok() && out=="candidate") ++wins;
        else if(!out.empty()) ++failures_with_text;
    };
    std::thread a(consume),b(consume);a.join();b.join();
    REQUIRE(wins==1U && failures_with_text==0U);
}
}  // namespace

int main() {
    test_valid_snapshot_and_atomic_consume();
    test_out_of_order_and_expired_requests_rejected();
    test_same_generation_conflict_fails_closed();
    test_new_instance_invalidates_old_state();
    test_expiry_and_clock_rollback_fail_closed();
    test_revoke_invalidates_requests_and_candidates();
    test_overflow_halts_instead_of_wrapping();
    test_instance_aba_and_latest_request_gate();
    test_current_snapshot_expiry_and_ttl_limit();
    test_publication_identity_survives_revocation_fault_and_expiry();
    test_rejected_publication_cannot_be_replayed_to_recover();
    test_invalid_request_ttl_does_not_halt_authority();
    test_concurrent_consume_exactly_once();
    std::cout << "test_broker_contract: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
