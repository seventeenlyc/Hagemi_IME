#include "synthetic_fixture.hpp"
#include "voice_runtime_coordinator.hpp"

#include <iostream>
#include <string>

int main() {
    using namespace hagemi::voice_session;
    using namespace hagemi::voice_runtime;
    using namespace hagemi::voice_runtime::fixture;

    FakeClock clock;
    VoiceSessionModel model(clock);
    SyntheticPcm16Source source;
    FakeVirtualTranscriber transcriber;
    AsrVoiceRuntimeCoordinator runtime(clock, model, &source, &transcriber);

    HostContext ctx;
    ctx.session_id = "sess_fixture";
    ctx.focus_id = "edit_box_1";
    ctx.permission_epoch = 1U;
    ctx.revision = 1U;
    ctx.asr_permission_granted = true;
    model.update_host_context(ctx);

    SessionConfig cfg;
    cfg.kind = SessionKind::Asr;
    cfg.locale = "zh-CN";
    cfg.max_duration_ms = 5000U;
    cfg.max_frames = 10U;
    cfg.confirm_ttl_ms = 2000U;
    model.configure(cfg);
    model.set_enabled(SessionKind::Asr, true);

    SessionConfirmation confirm;
    if (model.request_confirmation(SessionKind::Asr, confirm) != VoiceStatus::Ok) {
        std::cerr << "fixture: confirmation failed\n";
        return 1;
    }
    if (!runtime.start_asr(confirm).ok()) {
        std::cerr << "fixture: start_asr failed\n";
        return 1;
    }

    while (true) {
        const auto res = runtime.pump_one_frame();
        if (res.status == RuntimeStatus::SourceExhausted) {
            break;
        }
        if (!res.ok()) {
            std::cerr << "fixture: pump failed: " << res.status_code << "\n";
            return 1;
        }
        clock.advance(50U);
    }

    const auto cands = runtime.current_candidates();
    std::string selected;
    if (!cands.empty() &&
        runtime.verify_and_select_candidate(
            cands.back().session_seq, cands.back().result_seq, selected).ok()) {
        std::cout << "voice_runtime_fixture (SYNTHETIC SIMULATION): selected=\""
                  << selected << "\" bytes=" << runtime.total_bytes_fed() << "\n";
    } else {
        std::cerr << "fixture: no selectable candidate\n";
        return 1;
    }

    runtime.stop();
    runtime.stop();  // Idempotent
    return 0;
}