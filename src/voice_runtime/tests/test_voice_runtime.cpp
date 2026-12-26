#include "synthetic_fixture.hpp"
#include "voice_runtime_coordinator.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

// Release-safe assertion macro (never compiled out by -DNDEBUG).
#define REQUIRE(cond)                                                              \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::cerr << "REQUIRE FAILED at line " << __LINE__ << ": " #cond "\n"; \
            std::exit(1);                                                          \
        }                                                                          \
    } while (0)

namespace {

using namespace hagemi::voice_session;
using namespace hagemi::voice_runtime;
using namespace hagemi::voice_runtime::fixture;

HostContext make_valid_ctx() {
    HostContext ctx;
    ctx.session_id = "sess_1";
    ctx.focus_id = "focus_a";
    ctx.permission_epoch = 1U;
    ctx.revision = 1U;
    ctx.screen_locked = false;
    ctx.asr_permission_granted = true;
    ctx.live_permission_granted = false;
    return ctx;
}

SessionConfig make_asr_cfg(std::uint64_t max_dur_ms = 5000U,
                           std::size_t max_frames = 10U) {
    SessionConfig cfg;
    cfg.kind = SessionKind::Asr;
    cfg.encoding = AudioEncoding::Pcm16Le;
    cfg.sample_rate_hz = 16000U;
    cfg.channels = 1U;
    cfg.bits_per_sample = 16U;
    cfg.locale = "zh-CN";
    cfg.max_duration_ms = max_dur_ms;
    cfg.max_frames = max_frames;
    cfg.confirm_ttl_ms = 2000U;
    return cfg;
}

void test_default_off_never_opens_source_or_transcriber() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);

    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg());

    // ASR is OFF by default: confirmation must be denied and source/transcriber never opened.
    SessionConfirmation confirm;
    REQUIRE(model.request_confirmation(SessionKind::Asr, confirm) == VoiceStatus::FeatureDisabled);
    REQUIRE(!rt.start_asr(confirm).ok());
    REQUIRE(src.open_count == 0);
    REQUIRE(tr.open_count == 0);
    REQUIRE(src.close_count == 0);
    REQUIRE(tr.close_count == 0);
    REQUIRE(!rt.is_session_active());

    // Plain input path remains unaffected.
    const auto plain = rt.handle_plain_text_input("普通输入文本");
    REQUIRE(plain.accepted && plain.text == "普通输入文本");
}

void test_latest_candidate_only_and_stale_probe_rejected() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    src.total_chunks_to_emit = 3U;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);

    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg());
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation confirm;
    REQUIRE(model.request_confirmation(SessionKind::Asr, confirm) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(confirm).ok());
    REQUIRE(rt.is_session_active());
    REQUIRE(src.open_count == 1);
    REQUIRE(tr.open_count == 1);

    // Pump first transcript ("你好") and save it for stale-item probe.
    REQUIRE(rt.pump_one_frame().ok());
    const auto first_view = rt.current_candidates();
    REQUIRE(first_view.size() == 1U);
    REQUIRE(first_view[0].text == "你好");
    REQUIRE(!first_view[0].direct_commit_allowed);
    const VirtualCandidate stale_cand = first_view[0];
    clock.advance(50U);

    // Pump second transcript ("你好世界"): replaces first; UI must show ONLY latest candidate.
    REQUIRE(rt.pump_one_frame().ok());
    const auto second_view = rt.current_candidates();
    REQUIRE(second_view.size() == 1U);
    REQUIRE(second_view[0].text == "你好世界");
    REQUIRE(second_view[0].result_seq == 2U);
    REQUIRE(!second_view[0].direct_commit_allowed);
    clock.advance(50U);

    // Pump third chunk (no candidate) and hit SourceExhausted:
    // capture & transcriber MUST close immediately, while latest candidate remains selectable.
    REQUIRE(rt.pump_one_frame().ok());
    REQUIRE(rt.pump_one_frame().status == RuntimeStatus::SourceExhausted);
    REQUIRE(src.close_count == 1);
    REQUIRE(tr.close_count == 1);
    // Repeated SourceExhausted pump must NOT repeat close().
    REQUIRE(rt.pump_one_frame().status == RuntimeStatus::SourceExhausted);
    REQUIRE(src.close_count == 1);
    REQUIRE(tr.close_count == 1);

    REQUIRE(rt.total_bytes_fed() == 3U * 1600U);
    REQUIRE(rt.next_frame_seq() == 4U);
    REQUIRE(rt.last_result_seq() == 2U);

    // QA probe: stale candidate (result_seq 1) MUST be rejected with empty output.
    std::string stale_out = "non_empty_sentinel";
    REQUIRE(!rt.verify_and_select_candidate(
                 stale_cand.session_seq, stale_cand.result_seq, stale_out)
                 .ok());
    REQUIRE(stale_out.empty());

    // Latest valid candidate remains explicitly selectable within its original expiry window.
    std::string chosen;
    REQUIRE(rt.verify_and_select_candidate(
                second_view[0].session_seq, second_view[0].result_seq, chosen)
                .ok());
    REQUIRE(chosen == "你好世界");
    REQUIRE(rt.current_candidates().empty());

    // Double-consumption rejected with empty output.
    std::string dup_out = "sentinel";
    REQUIRE(rt.verify_and_select_candidate(
                second_view[0].session_seq, second_view[0].result_seq, dup_out)
                .status == RuntimeStatus::CandidateAlreadySelected);
    REQUIRE(dup_out.empty());

    // Wrong session_seq rejected with empty output.
    std::string wrong_out = "sentinel";
    REQUIRE(rt.verify_and_select_candidate(
                second_view[0].session_seq + 99U, second_view[0].result_seq, wrong_out)
                .status == RuntimeStatus::StaleDropped);
    REQUIRE(wrong_out.empty());

    // Repeated stop after SourceExhausted is idempotent and does NOT repeat close().
    rt.stop();
    rt.stop();
    REQUIRE(!rt.is_session_active());
    REQUIRE(src.close_count == 1);
    REQUIRE(tr.close_count == 1);
}

void test_external_ingest_prechecks_full_handle_without_disturbing_seq() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);

    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg());
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation c1;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c1) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c1).ok());
    REQUIRE(rt.pump_one_frame().ok());
    const auto cands = rt.current_candidates();
    REQUIRE(cands.size() == 1U);
    REQUIRE(rt.last_result_seq() == 1U);

    // Reject Live (non-ASR) handle before calling model_, preserving last_result_seq.
    SessionHandle live_handle;
    live_handle.instance_id = model.instance_id();
    live_handle.kind = SessionKind::Live;
    live_handle.session_seq = cands[0].session_seq;
    live_handle.session_label = "live_bad";
    REQUIRE(rt.ingest_external_virtual_result(live_handle, 5U, "live_text").status ==
            RuntimeStatus::StaleDropped);
    REQUIRE(rt.last_result_seq() == 1U);

    // Reject old instance_id.
    SessionHandle old_inst;
    old_inst.instance_id = model.instance_id() + 999U;
    old_inst.kind = SessionKind::Asr;
    old_inst.session_seq = cands[0].session_seq;
    old_inst.session_label = "bad_inst";
    REQUIRE(rt.ingest_external_virtual_result(old_inst, 6U, "old_inst_text").status ==
            RuntimeStatus::StaleDropped);
    REQUIRE(rt.last_result_seq() == 1U);

    // Reject old session_seq.
    SessionHandle old_seq;
    old_seq.instance_id = model.instance_id();
    old_seq.kind = SessionKind::Asr;
    old_seq.session_seq = cands[0].session_seq + 77U;
    old_seq.session_label = "bad_seq";
    REQUIRE(rt.ingest_external_virtual_result(old_seq, 7U, "old_seq_text").status ==
            RuntimeStatus::StaleDropped);
    REQUIRE(rt.last_result_seq() == 1U);

    // Reject mismatched session_label.
    SessionHandle bad_label;
    bad_label.instance_id = model.instance_id();
    bad_label.kind = SessionKind::Asr;
    bad_label.session_seq = cands[0].session_seq;
    bad_label.session_label = "mismatched_label";
    REQUIRE(rt.ingest_external_virtual_result(bad_label, 8U, "bad_label_text").status ==
            RuntimeStatus::StaleDropped);
    REQUIRE(rt.last_result_seq() == 1U);

    // Original candidate is still intact and selectable.
    REQUIRE(rt.current_candidates().size() == 1U);
    REQUIRE(rt.current_candidates()[0].text == "你好");
    rt.stop();
}

void test_open_fault_injection_closes_only_attempted_services() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg());
    model.set_enabled(SessionKind::Asr, true);

    // Case 1: source->open() returns false -> source closed once, transcriber NEVER opened/closed.
    {
        SyntheticPcm16Source src;
        src.fail_open = true;
        FakeVirtualTranscriber tr;
        AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
        SessionConfirmation c;
        REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
        REQUIRE(rt.start_asr(c).status == RuntimeStatus::SourceOpenFailed);
        REQUIRE(src.open_count == 1);
        REQUIRE(src.close_count == 1);
        REQUIRE(tr.open_count == 0);
        REQUIRE(tr.close_count == 0);
        REQUIRE(!rt.is_session_active());
        rt.stop();
        REQUIRE(src.close_count == 1);
        REQUIRE(tr.close_count == 0);
    }

    // Case 2: source->open() throws -> source closed once, transcriber NEVER opened/closed.
    {
        SyntheticPcm16Source src;
        src.throw_on_open = true;
        FakeVirtualTranscriber tr;
        AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
        SessionConfirmation c;
        REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
        REQUIRE(rt.start_asr(c).status == RuntimeStatus::SourceOpenFailed);
        REQUIRE(src.open_count == 1);
        REQUIRE(src.close_count == 1);
        REQUIRE(tr.open_count == 0);
        REQUIRE(tr.close_count == 0);
        REQUIRE(!rt.is_session_active());
    }

    // Case 3: transcriber->open() returns false -> both source and transcriber closed once each.
    {
        SyntheticPcm16Source src;
        FakeVirtualTranscriber tr;
        tr.fail_open = true;
        AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
        SessionConfirmation c;
        REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
        REQUIRE(rt.start_asr(c).status == RuntimeStatus::TranscriberOpenFailed);
        REQUIRE(src.open_count == 1);
        REQUIRE(src.close_count == 1);
        REQUIRE(tr.open_count == 1);
        REQUIRE(tr.close_count == 1);
        REQUIRE(!rt.is_session_active());
    }

    // Case 4: transcriber->open() throws -> both source and transcriber closed once each.
    {
        SyntheticPcm16Source src;
        FakeVirtualTranscriber tr;
        tr.throw_on_open = true;
        AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
        SessionConfirmation c;
        REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
        REQUIRE(rt.start_asr(c).status == RuntimeStatus::TranscriberOpenFailed);
        REQUIRE(src.open_count == 1);
        REQUIRE(src.close_count == 1);
        REQUIRE(tr.open_count == 1);
        REQUIRE(tr.close_count == 1);
        REQUIRE(!rt.is_session_active());
    }
}

void test_inactive_stop_and_dtor_do_not_revoke_pending_confirmation() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg());
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation pending;
    REQUIRE(model.request_confirmation(SessionKind::Asr, pending) == VoiceStatus::Ok);

    // An inactive coordinator calling stop() and being destroyed must NOT revoke pending token.
    {
        SyntheticPcm16Source src_idle;
        FakeVirtualTranscriber tr_idle;
        AsrVoiceRuntimeCoordinator idle_rt(clock, model, &src_idle, &tr_idle);
        idle_rt.stop();
    }

    SyntheticPcm16Source src_real;
    FakeVirtualTranscriber tr_real;
    AsrVoiceRuntimeCoordinator real_rt(clock, model, &src_real, &tr_real);
    REQUIRE(real_rt.start_asr(pending).ok());
    REQUIRE(real_rt.is_session_active());
    real_rt.stop();
    REQUIRE(!real_rt.is_session_active());
    REQUIRE(src_real.close_count == 1);
    REQUIRE(tr_real.close_count == 1);
}

void test_late_results_and_lifecycle_cancellation() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);

    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg(1000U, 10U));
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation c1;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c1) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c1).ok());
    REQUIRE(rt.pump_one_frame().ok());
    const auto old_cands = rt.current_candidates();
    REQUIRE(old_cands.size() == 1U);

    // Focus loss immediately ends session, drops candidates, and closes resources.
    rt.on_focus_change("focus_b");
    REQUIRE(!rt.is_session_active());
    REQUIRE(rt.current_candidates().empty());
    REQUIRE(src.close_count == 1);
    REQUIRE(tr.close_count == 1);

    std::string chosen = "sentinel";
    REQUIRE(rt.verify_and_select_candidate(
                old_cands[0].session_seq, old_cands[0].result_seq, chosen)
                .status == RuntimeStatus::StaleDropped);
    REQUIRE(chosen.empty());

    // Permission revocation ends session and drops candidates.
    HostContext ctx2 = make_valid_ctx();
    ctx2.focus_id = "focus_b";
    ctx2.revision = 2U;
    model.update_host_context(ctx2);

    SessionConfirmation c2;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c2) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c2).ok());
    REQUIRE(rt.pump_one_frame().ok());
    REQUIRE(!rt.current_candidates().empty());
    rt.on_permission_change(2U, false, false);
    REQUIRE(!rt.is_session_active());
    REQUIRE(rt.current_candidates().empty());

    // Expiry cancels session & rejects selection with empty output.
    HostContext ctx3 = ctx2;
    ctx3.permission_epoch = 3U;
    ctx3.asr_permission_granted = true;
    model.update_host_context(ctx3);
    SessionConfirmation c3;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c3) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c3).ok());
    REQUIRE(rt.pump_one_frame().ok());
    const auto exp_cands = rt.current_candidates();
    REQUIRE(exp_cands.size() == 1U);
    clock.advance(2000U);
    chosen = "sentinel";
    REQUIRE(rt.verify_and_select_candidate(
                exp_cands[0].session_seq, exp_cands[0].result_seq, chosen)
                .status == RuntimeStatus::StaleDropped);
    REQUIRE(chosen.empty());
    REQUIRE(!rt.is_session_active());
}

void test_errors_unavailable_and_frame_budgets() {
    FakeClock clock;
    VoiceSessionModel model(clock);

    // Unavailable services (nullptr) fail cleanly without affecting plain text input.
    AsrVoiceRuntimeCoordinator no_svc(clock, model, nullptr, nullptr);
    model.update_host_context(make_valid_ctx());
    model.configure(make_asr_cfg());
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation confirm;
    REQUIRE(model.request_confirmation(SessionKind::Asr, confirm) == VoiceStatus::Ok);
    REQUIRE(no_svc.start_asr(confirm).status == RuntimeStatus::ServiceUnavailable);
    REQUIRE(no_svc.handle_plain_text_input("abc").accepted);

    // Throwing transcriber during feed cleans up resources deterministically.
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    tr.throw_on_feed = true;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
    SessionConfirmation c2;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c2) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c2).ok());
    REQUIRE(rt.pump_one_frame().status == RuntimeStatus::TranscriberFailed);
    REQUIRE(!rt.is_session_active());
    REQUIRE(src.close_count == 1);
    REQUIRE(tr.close_count == 1);
    rt.stop();
    REQUIRE(src.close_count == 1);
    REQUIRE(tr.close_count == 1);

    // Frame budget exceeded cleans up resources immediately.
    tr.throw_on_feed = false;
    src.total_chunks_to_emit = 10U;
    src.bytes_per_chunk = 3200U;
    model.configure(make_asr_cfg(5000U, 2U));
    SessionConfirmation c3;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c3) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c3).ok());
    REQUIRE(rt.pump_one_frame().ok());
    REQUIRE(rt.pump_one_frame().ok());
    const auto over = rt.pump_one_frame();
    REQUIRE(over.status == RuntimeStatus::FrameRejected);
    REQUIRE(over.session_status == VoiceStatus::FrameLimitExceeded);
    REQUIRE(!rt.is_session_active());
    REQUIRE(src.close_count == 2);
    REQUIRE(tr.close_count == 2);

    // Oversized frame (> 3200 bytes) rejected by byte budget.
    src.bytes_per_chunk = 3202U;
    SessionConfirmation c4;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c4) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(c4).ok());
    REQUIRE(rt.pump_one_frame().status == RuntimeStatus::ByteBudgetExceeded);
    REQUIRE(!rt.is_session_active());
    REQUIRE(src.close_count == 3);
    REQUIRE(tr.close_count == 3);
}


void test_query_expiry_releases_and_pending_confirmation_survives() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
    model.update_host_context(make_valid_ctx());
    REQUIRE(model.configure(make_asr_cfg(500U, 10U)) == VoiceStatus::Ok);
    model.set_enabled(SessionKind::Asr, true);
    SessionConfirmation first;
    REQUIRE(model.request_confirmation(SessionKind::Asr, first) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(first).ok());
    REQUIRE(rt.pump_one_frame().ok());
    clock.advance(500U);
    REQUIRE(rt.current_candidates().empty());
    REQUIRE(src.close_count == 1 && tr.close_count == 1);
    REQUIRE(!rt.is_session_active());
    SessionConfirmation next;
    REQUIRE(model.request_confirmation(SessionKind::Asr, next) == VoiceStatus::Ok);
    rt.stop();
    REQUIRE(rt.start_asr(next).ok());
}
void test_expiry_during_partial_open_never_opens_transcriber() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
    model.update_host_context(make_valid_ctx());
    REQUIRE(model.configure(make_asr_cfg(500U, 10U)) == VoiceStatus::Ok);
    model.set_enabled(SessionKind::Asr, true);
    src.advance_clock_on_open=&clock; src.advance_ms=500U;
    SessionConfirmation first;
    REQUIRE(model.request_confirmation(SessionKind::Asr, first) == VoiceStatus::Ok);
    REQUIRE(!rt.start_asr(first).ok());
    REQUIRE(src.open_count == 1 && src.close_count == 1);
    REQUIRE(tr.open_count == 0 && tr.close_count == 0);
}
void test_external_sequence_is_not_result_count_and_eof_drops_late_result() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
    model.update_host_context(make_valid_ctx());
    REQUIRE(model.configure(make_asr_cfg()) == VoiceStatus::Ok);
    model.set_enabled(SessionKind::Asr, true);
    SessionConfirmation first;
    REQUIRE(model.request_confirmation(SessionKind::Asr, first) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(first).ok());
    REQUIRE(rt.ingest_external_virtual_result(src.last_handle, 1000U, "first").ok());
    REQUIRE(rt.pump_one_frame().ok());
    REQUIRE(rt.last_result_seq() == 1001U);
    REQUIRE(rt.pump_one_frame().ok());
    REQUIRE(rt.pump_one_frame().ok());
    REQUIRE(rt.pump_one_frame().status == RuntimeStatus::SourceExhausted);
    const auto before=rt.current_candidates();
    REQUIRE(before.size()==1U);
    REQUIRE(!rt.ingest_external_virtual_result(src.last_handle, 2000U, "late").ok());
    const auto after=rt.current_candidates();
    REQUIRE(after.size()==1U && after[0].result_seq==before[0].result_seq);
    REQUIRE(src.close_count==1 && tr.close_count==1);
}
}  // namespace

int main() {
    test_default_off_never_opens_source_or_transcriber();
    test_latest_candidate_only_and_stale_probe_rejected();
    test_external_ingest_prechecks_full_handle_without_disturbing_seq();
    test_open_fault_injection_closes_only_attempted_services();
    test_inactive_stop_and_dtor_do_not_revoke_pending_confirmation();
    test_late_results_and_lifecycle_cancellation();
    test_errors_unavailable_and_frame_budgets();
    test_query_expiry_releases_and_pending_confirmation_survives();
    test_expiry_during_partial_open_never_opens_transcriber();
    test_external_sequence_is_not_result_count_and_eof_drops_late_result();
    std::cout << "test_voice_runtime: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}