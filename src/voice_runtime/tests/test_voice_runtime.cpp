#include "synthetic_fixture.hpp"
#include "offline_voice_settings_source.hpp"
#include "voice_runtime_coordinator.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <type_traits>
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
void test_duplicate_or_stale_start_preserves_active_session() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator runtime(clock, model, &src, &tr);
    model.update_host_context(make_valid_ctx());
    REQUIRE(model.configure(make_asr_cfg()) == VoiceStatus::Ok);
    model.set_enabled(SessionKind::Asr, true);
    SessionConfirmation confirm;
    REQUIRE(model.request_confirmation(SessionKind::Asr, confirm) == VoiceStatus::Ok);
    REQUIRE(runtime.start_asr(confirm).ok());
    REQUIRE(runtime.pump_one_frame().ok());
    const auto candidate = runtime.current_candidates().at(0);
    const auto duplicate = runtime.start_asr(confirm);
    REQUIRE(duplicate.status == RuntimeStatus::InvalidState);
    REQUIRE(duplicate.session_status == VoiceStatus::SessionAlreadyActive);
    SessionConfirmation stale;
    stale.token_id = "fake";
    stale.kind = SessionKind::Asr;
    REQUIRE(!runtime.start_asr(stale).ok());
    REQUIRE(runtime.is_session_active());
    REQUIRE(src.open_count == 1 && src.close_count == 0);
    REQUIRE(tr.open_count == 1 && tr.close_count == 0);
    REQUIRE(runtime.current_candidates().at(0).text == candidate.text);
    std::string selected;
    REQUIRE(runtime.verify_and_select_candidate(candidate.session_seq, candidate.result_seq, selected).ok());
    REQUIRE(selected == candidate.text);
}

void test_owned_handle_does_not_stop_new_model_session() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator runtime(clock, model, &src, &tr);
    model.update_host_context(make_valid_ctx());
    REQUIRE(model.configure(make_asr_cfg()) == VoiceStatus::Ok);
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation c;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
    REQUIRE(runtime.start_asr(c).ok());
    const auto old_handle = src.last_handle;
    REQUIRE(model.session_is_current(old_handle));
    REQUIRE(model.stop_session_if_current(old_handle) == VoiceStatus::Ok);
    REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
    // Conditional stop, unlike channel-wide stop, cannot revoke a pending token.
    REQUIRE(model.stop_session_if_current(old_handle) == VoiceStatus::StaleSessionResultDropped);
    SessionHandle new_handle;
    REQUIRE(model.start_session(c, new_handle) == VoiceStatus::Ok);
    REQUIRE(model.session_is_current(new_handle));
    REQUIRE(!model.session_is_current(old_handle));
    REQUIRE(model.stop_session_if_current(old_handle) == VoiceStatus::StaleSessionResultDropped);
    runtime.stop();
    REQUIRE(!runtime.is_session_active());
    REQUIRE(model.session_is_current(new_handle));
    REQUIRE(src.close_count == 1 && tr.close_count == 1);
    REQUIRE(model.stop_session_if_current(new_handle) == VoiceStatus::Ok);
}

// A controllable fixture latch ensures cancellation returns while a callback
// is still blocked. No real sleep/device/network is needed in the callbacks.
class CallbackGate {
public:
    void block() {
        std::unique_lock<std::mutex> lock(mutex_);
        entered_ = true;
        changed_.notify_all();
        changed_.wait(lock, [&] { return released_; });
    }
    bool wait_entered() {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(2), [&] { return entered_; });
    }
    void release() {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = true;
        changed_.notify_all();
    }
private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool entered_ = false;
    bool released_ = false;
};

struct BlockingSource final : ISyntheticAudioSource {
    CallbackGate* open_gate = nullptr;
    CallbackGate* read_gate = nullptr;
    CallbackGate* close_gate = nullptr;
    bool eof = false;
    std::atomic<int> opens{0}, reads{0}, closes{0};
    std::atomic<bool> callback_active{false};
    SessionHandle last_handle;
    bool open(const SessionHandle& handle, const SessionConfig&) override {
        REQUIRE(!callback_active.exchange(true));
        ++opens;
        last_handle = handle;
        if (open_gate) open_gate->block();
        callback_active = false;
        return true;
    }
    RuntimeStatus read_next_chunk(SyntheticPcmChunk& out) override {
        REQUIRE(!callback_active.exchange(true));
        ++reads;
        if (read_gate) read_gate->block();
        out.pcm_bytes.assign(32U, 0);
        callback_active = false;
        return eof ? RuntimeStatus::SourceExhausted : RuntimeStatus::Ok;
    }
    void close() noexcept override {
        REQUIRE(!callback_active.exchange(true));
        ++closes;
        if (close_gate) close_gate->block();
        callback_active = false;
    }
};
struct BlockingTranscriber final : IVirtualTranscriber {
    CallbackGate* open_gate = nullptr;
    CallbackGate* feed_gate = nullptr;
    std::atomic<int> opens{0}, feeds{0}, closes{0};
    std::atomic<bool> callback_active{false};
    bool open(const SessionHandle&, const SessionConfig&) override {
        REQUIRE(!callback_active.exchange(true));
        ++opens;
        if (open_gate) open_gate->block();
        callback_active = false;
        return true;
    }
    RuntimeStatus feed_chunk(const SessionHandle&, std::uint64_t, const SyntheticPcmChunk&,
                             bool& has_candidate, std::string& text) override {
        REQUIRE(!callback_active.exchange(true));
        ++feeds;
        if (feed_gate) feed_gate->block();
        has_candidate = true;
        text = "synthetic result";
        callback_active = false;
        return RuntimeStatus::Ok;
    }
    void close() noexcept override {
        REQUIRE(!callback_active.exchange(true));
        ++closes;
        callback_active = false;
    }
};

void setup_model(VoiceSessionModel& model) {
    REQUIRE(model.update_host_context(make_valid_ctx()) == VoiceStatus::Ok);
    REQUIRE(model.configure(make_asr_cfg()) == VoiceStatus::Ok);
    model.set_enabled(SessionKind::Asr, true);
}
SessionConfirmation confirm_asr(VoiceSessionModel& model) {
    SessionConfirmation c;
    REQUIRE(model.request_confirmation(SessionKind::Asr, c) == VoiceStatus::Ok);
    return c;
}

template<class Callback>
void require_before_release(Callback&& callback, CallbackGate& gate) {
    auto task = std::async(std::launch::async, std::forward<Callback>(callback));
    const bool returned = task.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    // On a regression, unblock the in-flight callback before waiting/reporting.
    if (!returned) gate.release();
    task.get();
    REQUIRE(returned);
}

void test_cancel_during_source_open_and_transcriber_open() {
    for (const bool during_source : {true, false}) {
        FakeClock clock;
        VoiceSessionModel model(clock);
        BlockingSource src;
        BlockingTranscriber tr;
        AsrVoiceRuntimeCoordinator runtime(clock, model, &src, &tr);
        setup_model(model);
        CallbackGate gate;
        if (during_source) src.open_gate = &gate;
        else tr.open_gate = &gate;
        const auto confirm = confirm_asr(model);
        auto start = std::async(std::launch::async, [&] { return runtime.start_asr(confirm); });
        REQUIRE(gate.wait_entered());
        require_before_release([&] {
            runtime.on_lock_screen();
            REQUIRE(!runtime.is_session_active());
            REQUIRE(runtime.current_candidates().empty());
        }, gate);
        REQUIRE(src.closes == 0 && tr.closes == 0);  // no close racing blocked callback
        if (during_source) REQUIRE(tr.opens == 0);
        // Reauthorize context, but the old lease still owns the services.
        REQUIRE(model.update_host_context(make_valid_ctx()) == VoiceStatus::Ok);
        const auto next = confirm_asr(model);
        require_before_release([&] {
            REQUIRE(runtime.start_asr(next).status == RuntimeStatus::OperationInFlight);
            REQUIRE(runtime.pump_one_frame().status == RuntimeStatus::OperationInFlight);
        }, gate);
        gate.release();
        REQUIRE(start.get().status == RuntimeStatus::StaleDropped);
        REQUIRE(src.closes == 1);
        REQUIRE(tr.closes == (during_source ? 0 : 1));
        src.open_gate = nullptr; tr.open_gate = nullptr;
        REQUIRE(runtime.start_asr(next).ok());  // Busy did not consume consent
        runtime.stop();
        REQUIRE(src.closes == 2);
        REQUIRE(tr.closes == (during_source ? 1 : 2));
    }
}

void test_cancel_during_read_or_feed_drops_late_completion() {
    for (const bool during_read : {true, false}) {
        FakeClock clock;
        VoiceSessionModel model(clock);
        BlockingSource src;
        BlockingTranscriber tr;
        AsrVoiceRuntimeCoordinator runtime(clock, model, &src, &tr);
        setup_model(model);
        REQUIRE(runtime.start_asr(confirm_asr(model)).ok());
        CallbackGate gate;
        if (during_read) src.read_gate = &gate;
        else tr.feed_gate = &gate;
        auto pump = std::async(std::launch::async, [&] { return runtime.pump_one_frame(); });
        REQUIRE(gate.wait_entered());
        // No second pump can borrow the same source/transcriber.
        require_before_release([&] {
            REQUIRE(runtime.pump_one_frame().status == RuntimeStatus::OperationInFlight);
            REQUIRE(runtime.ingest_external_virtual_result(src.last_handle, 3U, "late").status ==
                    RuntimeStatus::OperationInFlight);
            runtime.on_permission_change(2U, false, false);
            REQUIRE(!runtime.is_session_active());
            REQUIRE(runtime.current_candidates().empty());
            std::string text = "sentinel";
            REQUIRE(!runtime.verify_and_select_candidate(src.last_handle.session_seq, 1U, text).ok());
            REQUIRE(text.empty());
        }, gate);
        REQUIRE(src.closes == 0 && tr.closes == 0);
        gate.release();
        REQUIRE(pump.get().status == RuntimeStatus::StaleDropped);
        REQUIRE(src.closes == 1 && tr.closes == 1);
        REQUIRE(tr.feeds == (during_read ? 0 : 1));
        REQUIRE(runtime.current_candidates().empty());
        REQUIRE(runtime.total_bytes_fed() == 0U && runtime.last_result_seq() == 0U);
        runtime.stop();
        REQUIRE(src.closes == 1 && tr.closes == 1);
    }
}

void test_new_out_of_band_session_rejects_old_in_flight_result() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    BlockingSource src;
    BlockingTranscriber tr;
    AsrVoiceRuntimeCoordinator runtime(clock, model, &src, &tr);
    setup_model(model);
    REQUIRE(runtime.start_asr(confirm_asr(model)).ok());
    const auto old_handle = src.last_handle;
    CallbackGate gate;
    tr.feed_gate = &gate;
    auto pump = std::async(std::launch::async, [&] { return runtime.pump_one_frame(); });
    REQUIRE(gate.wait_entered());
    REQUIRE(model.stop_session_if_current(old_handle) == VoiceStatus::Ok);
    SessionHandle new_handle;
    REQUIRE(model.start_session(confirm_asr(model), new_handle) == VoiceStatus::Ok);
    REQUIRE(model.session_is_current(new_handle));
    gate.release();
    REQUIRE(pump.get().status == RuntimeStatus::StaleDropped);
    REQUIRE(src.closes == 1 && tr.closes == 1);
    REQUIRE(runtime.current_candidates().empty());
    REQUIRE(!runtime.is_session_active());
    REQUIRE(model.session_is_current(new_handle));
    runtime.stop();
    REQUIRE(model.session_is_current(new_handle));
    REQUIRE(model.stop_session_if_current(new_handle) == VoiceStatus::Ok);
}

void test_close_never_holds_state_lock_and_blocks_new_borrow() {
    FakeClock clock;
    VoiceSessionModel model(clock);
    BlockingSource src;
    BlockingTranscriber tr;
    AsrVoiceRuntimeCoordinator runtime(clock, model, &src, &tr);
    setup_model(model);
    REQUIRE(runtime.start_asr(confirm_asr(model)).ok());
    CallbackGate gate;
    src.close_gate = &gate;
    auto closing = std::async(std::launch::async, [&] { runtime.stop(); });
    REQUIRE(gate.wait_entered());
    const auto next = confirm_asr(model);
    require_before_release([&] {
        REQUIRE(!runtime.is_session_active());
        REQUIRE(runtime.start_asr(next).status == RuntimeStatus::OperationInFlight);
        runtime.stop(); // idempotent while the previous closer is blocked
        REQUIRE(runtime.current_candidates().empty());
    }, gate);
    gate.release();
    closing.get();
    REQUIRE(src.closes == 1 && tr.closes == 1);
    src.close_gate = nullptr;
    REQUIRE(runtime.start_asr(next).ok());
    runtime.stop();
    REQUIRE(src.closes == 2 && tr.closes == 2);
}

class StepClock final : public IClock {
public:
    mutable std::atomic<std::uint64_t> ms{1000U};
    std::atomic<bool> stepping{false};
    std::uint64_t now_ms() const noexcept override {
        return stepping.load() ? ms.fetch_add(1U) : ms.load();
    }
};

void test_expiry_during_candidate_reverification() {
    for (const bool selecting : {false, true}) {
        StepClock clock;
        VoiceSessionModel model(clock);
        SyntheticPcm16Source src;
        FakeVirtualTranscriber tr;
        AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
        setup_model(model);
        REQUIRE(model.configure(make_asr_cfg(500U)) == VoiceStatus::Ok);
        REQUIRE(rt.start_asr(confirm_asr(model)).ok());
        REQUIRE(rt.pump_one_frame().ok());
        const auto candidate = rt.current_candidates().at(0);
        // tick and session_is_current see 1497/1498. The direct check sees
        // 1499; model.candidate_is_current now sees the exact 1500 deadline.
        clock.ms = candidate.expires_at_ms - 3U;
        clock.stepping = true;
        if (selecting) {
            std::string out = "sentinel";
            REQUIRE(!rt.verify_and_select_candidate(candidate.session_seq, candidate.result_seq, out).ok());
            REQUIRE(out.empty());
        } else {
            REQUIRE(rt.current_candidates().empty());
        }
        // No future tick/query is required to release resources.
        REQUIRE(src.close_count == 1 && tr.close_count == 1);
    }
}

void test_expiry_during_eof_read_closes_without_stale_candidate() {
    StepClock clock;
    VoiceSessionModel model(clock);
    BlockingSource src;
    BlockingTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(clock, model, &src, &tr);
    setup_model(model);
    REQUIRE(model.configure(make_asr_cfg(500U)) == VoiceStatus::Ok);
    REQUIRE(rt.start_asr(confirm_asr(model)).ok());
    REQUIRE(rt.pump_one_frame().ok());
    const auto candidate = rt.current_candidates().at(0);
    src.eof = true;
    CallbackGate gate;
    src.read_gate = &gate;
    auto pump = std::async(std::launch::async, [&] { return rt.pump_one_frame(); });
    REQUIRE(gate.wait_entered());
    clock.ms = candidate.expires_at_ms;
    gate.release();
    REQUIRE(pump.get().status == RuntimeStatus::StaleDropped);
    REQUIRE(src.closes == 1 && tr.closes == 1);
    REQUIRE(!rt.is_session_active());
    REQUIRE(rt.current_candidates().empty());
}

static_assert(!std::is_constructible_v<OfflineVoiceSettingsSource,FakeClock&&,
              hagemi::app_settings::AppSettingsStore&>,"temporary clocks must not bind");
static_assert(std::is_constructible_v<OfflineVoiceSettingsSource,FakeClock&,
              hagemi::app_settings::AppSettingsStore&>,"lvalue clocks remain supported");

class PrivateSettingsFixture {
public:
    PrivateSettingsFixture() {
        const auto base=std::filesystem::temp_directory_path();
        for (unsigned n=0;n<64;++n) {
            auto path=base/("hagemi-voice-settings-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count())+"-"+std::to_string(n));
            if (std::filesystem::create_directory(path)) { root=std::move(path); return; }
        }
        std::abort();
    }
    ~PrivateSettingsFixture() {
        std::error_code ec;
        if(!root.empty()) std::filesystem::remove_all(root,ec);
    }
    std::filesystem::path root;
    std::filesystem::path file() const { return root/"settings.cfg"; }
};

hagemi::app_settings::AppSettings voice_test_settings() {
    hagemi::app_settings::AppSettings cfg;
    cfg.ai_features_enabled=true;
    cfg.cloud_calls_enabled=true;
    cfg.voice_input_enabled=true;
    cfg.live_companion_enabled=true;
    cfg.provider=hagemi::app_settings::ProviderChoice::GeminiApi;
    cfg.model_id="models/fixture";
    return cfg;
}

void test_real_isolated_settings_reload_and_runtime() {
    PrivateSettingsFixture temp;
    hagemi::app_settings::AppSettingsStore store(temp.root,temp.file());
    FakeClock clock;
    OfflineVoiceSettingsSource settings(clock,store);
    auto& model=settings.model();
    SyntheticPcm16Source src;
    FakeVirtualTranscriber tr;
    AsrVoiceRuntimeCoordinator rt(settings.clock(),model,&src,&tr);
    REQUIRE(model.update_host_context(make_valid_ctx()) == VoiceStatus::Ok);
    REQUIRE(model.configure(make_asr_cfg()) == VoiceStatus::Ok);
    REQUIRE(!model.is_enabled(SessionKind::Asr));
    REQUIRE(settings.reload(10000) == VoiceStatus::InvalidInput); // missing
    auto cfg=voice_test_settings();
    REQUIRE(store.save(cfg).ok());
    REQUIRE(settings.reload(10001) == VoiceStatus::InvalidInput);
    REQUIRE(!model.is_enabled(SessionKind::Asr));
    REQUIRE(settings.reload(10000) == VoiceStatus::Ok);
    REQUIRE(model.is_enabled(SessionKind::Asr) && model.is_enabled(SessionKind::Live));
    auto stale=confirm_asr(model);
    REQUIRE(settings.reload(10000) == VoiceStatus::Ok); // identical bytes, new generation
    REQUIRE(!rt.start_asr(stale,"fixture").ok());
    REQUIRE(src.open_count==0 && tr.open_count==0);
    auto fresh=confirm_asr(model);
    REQUIRE(!rt.start_asr(fresh,"wrong").ok());
    REQUIRE(rt.start_asr(fresh,"fixture").ok());
    REQUIRE(rt.pump_one_frame().ok());
    auto candidate=rt.current_candidates().at(0);
    REQUIRE(settings.reload(10000) == VoiceStatus::Ok); // active session revoked
    REQUIRE(rt.current_candidates().empty());
    REQUIRE(src.close_count==1 && tr.close_count==1);
    std::string output="sentinel";
    REQUIRE(!rt.verify_and_select_candidate(candidate.session_seq,candidate.result_seq,output).ok());
    REQUIRE(output.empty());
    REQUIRE(rt.start_asr(confirm_asr(model),"fixture").ok());
    cfg.voice_input_enabled=false;
    REQUIRE(store.save(cfg).ok());
    REQUIRE(settings.reload(10000) == VoiceStatus::Ok);
    REQUIRE(!model.is_enabled(SessionKind::Asr) && model.is_enabled(SessionKind::Live));
    REQUIRE(!rt.is_session_active());
    REQUIRE(src.close_count==2 && tr.close_count==2);
    { std::ofstream out(temp.file(),std::ios::binary|std::ios::trunc); out<<"corrupt"; }
    REQUIRE(settings.reload(10000) == VoiceStatus::InvalidInput);
    REQUIRE(!model.is_enabled(SessionKind::Live));
    cfg.voice_input_enabled=true;
    REQUIRE(store.save(cfg).ok());
    REQUIRE(settings.reload(10000) == VoiceStatus::Ok);
    clock.advance(9999);
    REQUIRE(model.is_enabled(SessionKind::Asr));
    clock.advance(1);
    REQUIRE(!model.is_enabled(SessionKind::Asr));
    REQUIRE(settings.reload(10000) == VoiceStatus::Ok);
    settings.revoke();
    REQUIRE(!model.is_enabled(SessionKind::Live));
    REQUIRE(store.load().ok() && store.load().settings==cfg); // no write by source
}

class ReadBudgetClock final : public IClock {
public:
    mutable unsigned reads=0;
    std::uint64_t first=1000, later=1000;
    std::uint64_t now_ms() const noexcept override { return reads++==0 ? first : later; }
};

void test_settings_read_budget_and_sticky_clock() {
    PrivateSettingsFixture temp;
    hagemi::app_settings::AppSettingsStore store(temp.root,temp.file());
    REQUIRE(store.save(voice_test_settings()).ok());
    ReadBudgetClock partial;
    partial.later=2000;
    OfflineVoiceSettingsSource budget(partial,store);
    REQUIRE(budget.reload(10000)==VoiceStatus::Ok);
    partial.later=10999;
    REQUIRE(budget.model().is_enabled(SessionKind::Asr));
    partial.later=11000;
    REQUIRE(!budget.model().is_enabled(SessionKind::Asr));
    ReadBudgetClock slow;
    slow.later=11000;
    OfflineVoiceSettingsSource expired(slow,store);
    REQUIRE(expired.reload(10000)==VoiceStatus::InvalidInput);
    REQUIRE(!expired.model().is_enabled(SessionKind::Asr));
    ReadBudgetClock rollback;
    rollback.later=999;
    OfflineVoiceSettingsSource bad(rollback,store);
    REQUIRE(bad.reload(10000)==VoiceStatus::ClockRollback);
    rollback.later=2000;
    REQUIRE(bad.reload(10000)==VoiceStatus::ClockRollback);
    REQUIRE(!bad.model().is_enabled(SessionKind::Asr));
    REQUIRE(bad.model().instance_id()!=expired.model().instance_id());
}

}  // namespace

int main() {
    test_real_isolated_settings_reload_and_runtime();
    test_settings_read_budget_and_sticky_clock();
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
    test_duplicate_or_stale_start_preserves_active_session();
    test_owned_handle_does_not_stop_new_model_session();
    test_cancel_during_source_open_and_transcriber_open();
    test_cancel_during_read_or_feed_drops_late_completion();
    test_new_out_of_band_session_rejects_old_in_flight_result();
    test_close_never_holds_state_lock_and_blocks_new_borrow();
    test_expiry_during_candidate_reverification();
    test_expiry_during_eof_read_closes_without_stale_candidate();
    std::cout << "test_voice_runtime: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}