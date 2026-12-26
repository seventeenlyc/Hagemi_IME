#include "voice_session_model.hpp"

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

class FakeClock final : public hagemi::voice_session::IClock {
public:
    explicit FakeClock(std::uint64_t start_ms = 1000) : now_(start_ms) {}
    std::uint64_t now_ms() const noexcept override { return now_.load(); }
    void set(std::uint64_t ms) noexcept { now_.store(ms); }
    void advance(std::uint64_t delta_ms) noexcept { now_.fetch_add(delta_ms); }
private:
    std::atomic<std::uint64_t> now_;
};

hagemi::voice_session::HostContext make_host_ctx(bool asr_perm = true, bool live_perm = true) {
    return {"sess_1", "hwnd_1", 1, 1, false, asr_perm, live_perm};
}

hagemi::voice_session::SessionConfig make_cfg(hagemi::voice_session::SessionKind kind,
                                              std::uint64_t max_duration_ms = 5000,
                                              std::size_t max_frames = 10) {
    hagemi::voice_session::SessionConfig c;
    c.kind = kind;
    c.encoding = hagemi::voice_session::AudioEncoding::Pcm16Le;
    c.sample_rate_hz = 16000;
    c.channels = 1;
    c.bits_per_sample = 16;
    c.locale = "zh-CN";
    c.max_duration_ms = max_duration_ms;
    c.max_frames = max_frames;
    c.confirm_ttl_ms = 2000;
    return c;
}

// 3200 bytes = 100ms of 16kHz mono PCM16
hagemi::voice_session::SyntheticAudioFrame make_frame(std::size_t bytes = 3200) {
    return {hagemi::voice_session::AudioEncoding::Pcm16Le, 16000, 1, 16, bytes};
}

} // namespace

int main() {
    using namespace hagemi::voice_session;

    // 1. QA #1: Invalid host update & empty focus invalidate old session/context; explicit per-channel permission gating.
    {
        FakeClock clock;
        VoiceSessionModel m(clock);
        m.update_host_context(make_host_ctx(false, false));
        m.set_enabled(SessionKind::Asr, true);
        m.set_enabled(SessionKind::Live, true);
        m.configure(make_cfg(SessionKind::Asr));
        m.configure(make_cfg(SessionKind::Live));

        SessionConfirmation conf;
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::PermissionDenied, "ASR permission denied");
        REQUIRE(m.request_confirmation(SessionKind::Live, conf) == VoiceStatus::PermissionDenied, "Live permission denied");

        // Publish valid ASR-only permission: Live still denied.
        m.update_host_context(make_host_ctx(true, false));
        REQUIRE(m.request_confirmation(SessionKind::Live, conf) == VoiceStatus::PermissionDenied, "Live stays denied");
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::Ok, "ASR confirm ok");
        SessionHandle h;
        REQUIRE(m.start_session(conf, h) == VoiceStatus::Ok, "ASR start ok");

        // Invalid host update MUST terminate active session & clear host context.
        HostContext bad_ctx{"", "hwnd_1", 1, 2, false, true, true};
        REQUIRE(m.update_host_context(bad_ctx) == VoiceStatus::InvalidInput, "invalid host rejected");
        VirtualCandidate vc;
        REQUIRE(m.ingest_virtual_result(h, 1, "你好", vc) == VoiceStatus::StaleSessionResultDropped, "old session invalidated");
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::HostContextMissing, "must republish valid host");

        // Empty focus invalidates host context so new confirm cannot be issued.
        m.update_host_context(make_host_ctx(true, true));
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::Ok, "reconfirm ok");
        REQUIRE(m.start_session(conf, h) == VoiceStatus::Ok, "restart ok");
        m.on_focus_change("");
        REQUIRE(!m.indicators().asr_active, "empty focus ended session");
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::HostContextMissing, "empty focus blocks confirm");
    }

    // 2. QA #2: Instance-scoped token_id & session_label prevent spoofing instance_id across A and B.
    {
        FakeClock clock;
        VoiceSessionModel a(clock), b(clock);
        a.update_host_context(make_host_ctx());
        b.update_host_context(make_host_ctx());
        a.set_enabled(SessionKind::Asr, true);
        b.set_enabled(SessionKind::Asr, true);
        a.configure(make_cfg(SessionKind::Asr));
        b.configure(make_cfg(SessionKind::Asr));

        SessionConfirmation ca, cb;
        REQUIRE(a.request_confirmation(SessionKind::Asr, ca) == VoiceStatus::Ok, "confirm A");
        REQUIRE(b.request_confirmation(SessionKind::Asr, cb) == VoiceStatus::Ok, "confirm B");

        // Spoofing A's instance_id to B MUST still fail because token_id is instance-scoped.
        SessionConfirmation spoof = ca;
        spoof.instance_id = b.instance_id();
        SessionHandle hb;
        REQUIRE(b.start_session(spoof, hb) == VoiceStatus::ConfirmationInvalid, "spoofed token A rejected on B");

        SessionHandle ha;
        REQUIRE(a.start_session(ca, ha) == VoiceStatus::Ok, "start A ok");
        REQUIRE(b.start_session(cb, hb) == VoiceStatus::Ok, "start B ok");

        // Spoofing A's handle instance_id to B MUST fail because session_label is instance-scoped.
        SessionHandle h_spoof = ha;
        h_spoof.instance_id = b.instance_id();
        VirtualCandidate vc;
        REQUIRE(b.ingest_virtual_result(h_spoof, 1, "你好", vc) == VoiceStatus::StaleSessionResultDropped,
                "spoofed handle A rejected on B");
    }

    // 3. QA #3: Cumulative PCM16 audio duration cap (500ms rejects 6th 100ms frame) + monotonic seq.
    {
        FakeClock clock;
        VoiceSessionModel m(clock);
        m.update_host_context(make_host_ctx());
        m.set_enabled(SessionKind::Asr, true);
        m.configure(make_cfg(SessionKind::Asr, 500, 10)); // 500ms max, 10 frames max

        SessionConfirmation conf;
        SessionHandle h;
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::Ok, "confirm");
        REQUIRE(m.start_session(conf, h) == VoiceStatus::Ok, "start");

        // 5 frames x 100ms = 500ms allowed; 6th 100ms frame exceeds duration cap!
        for (std::uint64_t seq = 1; seq <= 5; ++seq) {
            REQUIRE(m.accept_audio_frame(h, seq, make_frame(3200)) == VoiceStatus::Ok, "100ms frame within 500ms");
        }
        // Duplicate / out-of-order frame seq rejected before accepting.
        REQUIRE(m.accept_audio_frame(h, 5, make_frame(3200)) == VoiceStatus::OutOfOrderSequence, "dup frame seq rejected");
        REQUIRE(m.accept_audio_frame(h, 6, make_frame(3200)) == VoiceStatus::DurationExceeded, "6th 100ms frame exceeds 500ms");
        REQUIRE(!m.indicators().asr_active, "duration cap ended session");

        // Monotonic result sequence check on a fresh session.
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::Ok, "reconfirm");
        REQUIRE(m.start_session(conf, h) == VoiceStatus::Ok, "restart");
        VirtualCandidate vc;
        REQUIRE(m.ingest_virtual_result(h, 1, "你好", vc) == VoiceStatus::Ok &&
                vc.instance_id == m.instance_id() && vc.kind == SessionKind::Asr &&
                vc.session_seq == h.session_seq && vc.result_seq == 1 && !vc.direct_commit_allowed,
                "candidate carries full binding and direct_commit_allowed=false");
        REQUIRE(m.ingest_virtual_result(h, 1, "重复", vc) == VoiceStatus::OutOfOrderSequence, "dup result seq rejected");
        REQUIRE(m.ingest_virtual_result(h, 0, "零", vc) == VoiceStatus::OutOfOrderSequence, "zero result seq rejected");
    }

    // 4. QA #4: indicators() auto-clears on deadline expiry & clock rollback via tick()/query.
    {
        FakeClock clock(1000);
        VoiceSessionModel m(clock);
        m.update_host_context(make_host_ctx());
        m.set_enabled(SessionKind::Live, true);
        m.configure(make_cfg(SessionKind::Live, 500, 10));

        SessionConfirmation conf;
        SessionHandle h;
        REQUIRE(m.request_confirmation(SessionKind::Live, conf) == VoiceStatus::Ok, "confirm Live");
        REQUIRE(m.start_session(conf, h) == VoiceStatus::Ok, "start Live");
        REQUIRE(m.indicators().live_active && m.indicators().live_indicator_visible, "Live active before deadline");

        clock.advance(500);
        // Without any external stop call, indicators() MUST auto-expire and clear!
        auto ind = m.indicators();
        REQUIRE(!ind.live_active && !ind.live_indicator_visible && !ind.mic_indicator_visible,
                "indicators auto-cleared on expiry");
        VirtualCandidate vc;
        REQUIRE(m.ingest_virtual_result(h, 1, "迟到", vc) == VoiceStatus::StaleSessionResultDropped,
                "expired session drops late result");
    }

    // 5. QA #5: U+034F (CGJ), Hangul filler, variation selector, and Unicode noncharacter rejected.
    {
        FakeClock clock;
        VoiceSessionModel m(clock);
        m.update_host_context(make_host_ctx());
        m.set_enabled(SessionKind::Asr, true);
        m.configure(make_cfg(SessionKind::Asr));

        SessionConfirmation conf;
        SessionHandle h;
        REQUIRE(m.request_confirmation(SessionKind::Asr, conf) == VoiceStatus::Ok, "confirm");
        REQUIRE(m.start_session(conf, h) == VoiceStatus::Ok, "start");

        VirtualCandidate vc;
        REQUIRE(m.ingest_virtual_result(h, 1, "\xCD\x8F", vc) == VoiceStatus::InvalidTranscriptText, "U+034F CGJ rejected");
        REQUIRE(m.ingest_virtual_result(h, 2, "\xE3\x85\xA4", vc) == VoiceStatus::InvalidTranscriptText, "U+3164 filler rejected");
        REQUIRE(m.ingest_virtual_result(h, 3, "\xEF\xB8\x8F", vc) == VoiceStatus::InvalidTranscriptText, "variation selector rejected");
        REQUIRE(m.ingest_virtual_result(h, 4, "\xEF\xBF\xBE", vc) == VoiceStatus::InvalidTranscriptText, "U+FFFE noncharacter rejected");
        REQUIRE(m.ingest_virtual_result(h, 5, "   \u3000 ", vc) == VoiceStatus::InvalidTranscriptText, "whitespace-only rejected");
    }

    // 6. Dual-channel isolation & 8-thread concurrent start race (1 Ok, 7 fail).
    {
        FakeClock clock;
        VoiceSessionModel m(clock);
        m.update_host_context(make_host_ctx());
        m.set_enabled(SessionKind::Asr, true);
        m.set_enabled(SessionKind::Live, true);
        m.configure(make_cfg(SessionKind::Asr));
        m.configure(make_cfg(SessionKind::Live));

        SessionConfirmation ca, cl;
        SessionHandle ha, hl;
        REQUIRE(m.request_confirmation(SessionKind::Asr, ca) == VoiceStatus::Ok, "confirm ASR");
        REQUIRE(m.request_confirmation(SessionKind::Live, cl) == VoiceStatus::Ok, "confirm Live");
        REQUIRE(m.start_session(ca, ha) == VoiceStatus::Ok, "start ASR");
        m.set_enabled(SessionKind::Live, false);
        REQUIRE(m.indicators().asr_active && !m.indicators().live_active, "disabling Live does not kill ASR");

        m.stop_session(SessionKind::Asr);
        REQUIRE(m.request_confirmation(SessionKind::Asr, ca) == VoiceStatus::Ok, "confirm for race");
        std::atomic<int> ok_count{0}, fail_count{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 8; ++i) {
            threads.emplace_back([&]() {
                SessionHandle tmp;
                if (m.start_session(ca, tmp) == VoiceStatus::Ok) {
                    ok_count.fetch_add(1);
                } else {
                    fail_count.fetch_add(1);
                }
            });
        }
        for (auto& t : threads) {
            t.join();
        }
        REQUIRE(ok_count.load() == 1 && fail_count.load() == 7, "exactly 1 concurrent start succeeds");
    }

    // Independent QA: focus/permission events require full republication,
    // candidate display validation, expires/rollback, stale result and limits.
    {
        FakeClock clock;
        VoiceSessionModel m(clock);
        SessionConfirmation c;
        SessionHandle h;
        VirtualCandidate v, newer;
        auto cfg=make_cfg(SessionKind::Asr,500,10);
        REQUIRE(!m.is_enabled(SessionKind::Asr) && !m.is_enabled(SessionKind::Live),"default OFF");
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::HostContextMissing,"host required");
        REQUIRE(m.update_host_context(make_host_ctx())==VoiceStatus::Ok,"publish host");
        m.set_enabled(SessionKind::Asr,true); m.configure(cfg);
        m.on_focus_change("other_valid_focus");
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::HostContextMissing,"valid focus event requires new publication");
        REQUIRE(m.update_host_context(make_host_ctx())==VoiceStatus::Ok,"republish");
        m.on_permission_change(2,true,true);
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::HostContextMissing,"permission event requires new publication");
        REQUIRE(m.update_host_context(make_host_ctx())==VoiceStatus::Ok,"republish after permission");
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::Ok &&
                m.start_session(c,h)==VoiceStatus::Ok,"start");
        REQUIRE(m.ingest_virtual_result(h,1,"fixture",v)==VoiceStatus::Ok && m.candidate_is_current(v),"current candidate");
        auto altered=v; altered.text="different";
        REQUIRE(!m.candidate_is_current(altered),"changed candidate not current");
        altered=v; altered.direct_commit_allowed=true;
        REQUIRE(!m.candidate_is_current(altered),"no direct commit");
        REQUIRE(m.ingest_virtual_result(h,2,"next",newer)==VoiceStatus::Ok &&
                !m.candidate_is_current(v) && m.candidate_is_current(newer),"only latest candidate accepted");
        REQUIRE(m.ingest_virtual_result(h,3,"\xf3\xa0\x80\x81",v)==VoiceStatus::InvalidTranscriptText,
                "invisible tag rejected");
        clock.set(999);
        REQUIRE(m.tick()==VoiceStatus::ClockRollback && !m.candidate_is_current(newer),"rollback revoked");
        clock.set(1001);
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::HostContextMissing,"rollback requires new host");
        REQUIRE(m.update_host_context(make_host_ctx())==VoiceStatus::Ok,"republish after rollback");
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::Ok,"confirm for expiry");
        clock.advance(cfg.confirm_ttl_ms);
        REQUIRE(m.tick()==VoiceStatus::Ok && m.start_session(c,h)==VoiceStatus::ConfirmationExpired,"tick expired pending");
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::Ok && m.start_session(c,h)==VoiceStatus::Ok,"restart");
        REQUIRE(m.ingest_virtual_result(h,1,"fresh",v)==VoiceStatus::Ok && m.candidate_is_current(v),"fresh result");
        clock.advance(500);
        REQUIRE(!m.candidate_is_current(v) && !m.indicators().asr_active,"expiry no display or activity");
        REQUIRE(m.request_confirmation(SessionKind::Asr,c)==VoiceStatus::Ok && m.start_session(c,h)==VoiceStatus::Ok,"restart");
        cfg.locale="";
        REQUIRE(m.configure(cfg)==VoiceStatus::InvalidInput && !m.indicators().asr_active,"invalid config revokes");
    }
    std::cout << "test_voice_session: ALL CHECKS PASSED (Release-safe REQUIRE)\n";
    return 0;
}
