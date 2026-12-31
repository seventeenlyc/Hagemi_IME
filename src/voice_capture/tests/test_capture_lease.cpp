#include "pcm_capture_lease.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>
using namespace hagemi::voice_capture;
#define REQUIRE(x) do { if (!(x)) { std::cerr << "capture check failed: " << __LINE__ << "\n"; std::abort(); } } while(false)

class Clock final : public vs::IClock {
public:
    std::uint64_t now_ms() const noexcept override { return now.load(); }
    std::atomic<std::uint64_t> now{1000};
};

static vs::SessionHandle start(vs::VoiceSessionModel& model, vs::SessionKind kind=vs::SessionKind::Asr) {
    model.set_enabled(kind,true);
    vs::SessionConfig c;
    c.kind=kind; c.encoding=vs::AudioEncoding::Pcm16Le;
    c.sample_rate_hz=16000; c.channels=1; c.bits_per_sample=16;
    c.locale="zh-CN"; c.max_duration_ms=5000; c.max_frames=100; c.confirm_ttl_ms=2000;
    REQUIRE(model.configure(c)==vs::VoiceStatus::Ok);
    REQUIRE(model.update_host_context({"session","focus",1,1,false,true,true})==vs::VoiceStatus::Ok);
    vs::SessionConfirmation confirm;
    REQUIRE(model.request_confirmation(kind,confirm)==vs::VoiceStatus::Ok);
    vs::SessionHandle h;
    REQUIRE(model.start_session(confirm,h)==vs::VoiceStatus::Ok);
    return h;
}
class FakeDevice final : public ICaptureDevice {
public:
    bool open() override {
        ++opens;
        if (block_open) wait();
        return open_ok;
    }
    ReadStatus read(PcmFrame& frame, std::uint32_t wait_ms) override {
        ++reads; REQUIRE(wait_ms==kReadWaitMs);
        if(block_read) wait();
        // Deliberately leave nonzero bytes even on failure or cancellation,
        // ensuring the lease must erase rather than rely on the driver.
        std::fill_n(frame.writable_data(), kFrameCapacity, std::uint8_t{0x5a});
        if (!invalid_size) REQUIRE(frame.set_size(bytes));
        return read_status;
    }
    void interrupt() noexcept override {
        { std::lock_guard<std::mutex> l(mutex); interrupted=true; }
        cv.notify_all();
        ++interrupts;
    }
    void close() noexcept override { ++closes; }
    void wait() {
        std::unique_lock<std::mutex> l(mutex);
        entered=true; cv.notify_all();
        REQUIRE(cv.wait_for(l,std::chrono::seconds(2),[&]{return interrupted;}));
    }
    void wait_entered() {
        std::unique_lock<std::mutex> l(mutex);
        REQUIRE(cv.wait_for(l,std::chrono::seconds(2),[&]{return entered;}));
    }
    std::atomic<int> opens{0}, reads{0}, closes{0}, interrupts{0};
    bool open_ok=true, invalid_size=false, block_read=false, block_open=false;
    std::size_t bytes=320;
    ReadStatus read_status=ReadStatus::Frame;
private:
    std::mutex mutex;
    std::condition_variable cv;
    bool interrupted=false, entered=false;
};
static bool erased(const PcmFrame& frame) {
    return frame.size()==0 && std::all_of(frame.data(),frame.data()+kFrameCapacity,
                                         [](std::uint8_t c){return c==0;});
}
int main() {
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter;
        const auto h=start(m);
        PcmCaptureLease disabled(m,h,d,arbiter);
        REQUIRE(disabled.start()==CaptureStatus::Denied && d.opens==0);
        REQUIRE(m.session_is_current(h));
        auto stale=h; stale.session_label+="bad";
        PcmCaptureLease forged(m,stale,d,arbiter,true);
        REQUIRE(forged.start()==CaptureStatus::Denied && d.opens==0);
        PcmCaptureLease precancel(m,h,d,arbiter,true);
        precancel.cancel();
        REQUIRE(precancel.start()==CaptureStatus::Denied && d.opens==0 && d.interrupts==0);
        REQUIRE(m.session_is_current(h));
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m);
        PcmCaptureLease lease(m,h,d,arbiter,true,640);
        PcmFrame frame;
        REQUIRE(lease.start()==CaptureStatus::Ready && d.opens==1);
        d.read_status=ReadStatus::Timeout;
        REQUIRE(lease.next(frame)==CaptureStatus::Timeout && erased(frame));
        d.read_status=ReadStatus::Frame;
        REQUIRE(lease.next(frame)==CaptureStatus::Frame && frame.size()==320);
        REQUIRE(lease.next(frame)==CaptureStatus::Frame && frame.size()==320);
        REQUIRE(lease.next(frame)==CaptureStatus::Exhausted && erased(frame));
        REQUIRE(d.closes==1 && m.session_is_current(h)); // allow following transcription
        REQUIRE(lease.start()==CaptureStatus::Denied);
        lease.finish_capture(); REQUIRE(d.closes==1);
        lease.cancel(); REQUIRE(!m.session_is_current(h));
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice first, second, alternate;
        CaptureArbiter arbiter, other_arbiter;
        const auto h=start(m);
        first.bytes=kFrameCapacity;
        PcmCaptureLease a(m,h,first,arbiter,true);
        PcmFrame frame;
        REQUIRE(a.start()==CaptureStatus::Ready);
        for(std::size_t n=0;n<kAsrCaptureBytes/kFrameCapacity;++n)
            REQUIRE(a.next(frame)==CaptureStatus::Frame);
        REQUIRE(a.next(frame)==CaptureStatus::Exhausted && first.closes==1);
        REQUIRE(m.session_is_current(h)); // transcript still authorized
        PcmCaptureLease b(m,h,second,arbiter,true);
        REQUIRE(b.start()==CaptureStatus::Denied && second.opens==0);
        PcmCaptureLease c2(m,h,alternate,other_arbiter,true);
        REQUIRE(c2.start()==CaptureStatus::Denied && alternate.opens==0);
        REQUIRE(m.session_is_current(h)); // refusal did not revoke transcription
        REQUIRE(m.stop_session_if_current(h)==vs::VoiceStatus::Ok);
        const auto fresh=start(m);
        REQUIRE(fresh.session_seq!=h.session_seq);
        PcmCaptureLease retry(m,fresh,second,arbiter,true);
        REQUIRE(retry.start()==CaptureStatus::Ready && second.opens==1);
        retry.finish_capture();
        REQUIRE(second.closes==1 && m.session_is_current(fresh));
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m);
        d.open_ok=false;
        PcmCaptureLease lease(m,h,d,arbiter,true);
        REQUIRE(lease.start()==CaptureStatus::Fault && d.opens==1 && d.closes==1);
        REQUIRE(!m.session_is_current(h));
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m);
        PcmCaptureLease lease(m,h,d,arbiter,true,200);
        PcmFrame frame;
        REQUIRE(lease.start()==CaptureStatus::Ready);
        REQUIRE(lease.next(frame)==CaptureStatus::Fault && erased(frame));
        REQUIRE(d.closes==1 && !m.session_is_current(h));
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m);
        PcmCaptureLease lease(m,h,d,arbiter,true);
        PcmFrame frame; d.invalid_size=true;
        REQUIRE(lease.start()==CaptureStatus::Ready);
        REQUIRE(lease.next(frame)==CaptureStatus::Fault && erased(frame) && d.closes==1);
        REQUIRE(!m.session_is_current(h));
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m);
        PcmCaptureLease lease(m,h,d,arbiter,true);
        PcmFrame frame;
        REQUIRE(lease.start()==CaptureStatus::Ready);
        m.on_focus_change("new-focus");
        const auto replacement=start(m);
        REQUIRE(lease.next(frame)==CaptureStatus::Cancelled && erased(frame) && d.reads==0);
        REQUIRE(d.closes==1 && m.session_is_current(replacement));
    }
    for(bool opening : {false,true}) {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m);
        d.block_open=opening; d.block_read=!opening;
        PcmCaptureLease lease(m,h,d,arbiter,true);
        CaptureStatus status=CaptureStatus::Denied;
        bool frame_erased=false;
        std::thread owner([&]{
            PcmFrame frame;
            const auto first=lease.start();
            status=opening ? first : lease.next(frame);
            frame_erased=erased(frame);
        });
        d.wait_entered();
        lease.cancel();
        REQUIRE(!m.session_is_current(h));
        owner.join();
        REQUIRE(status==CaptureStatus::Cancelled && frame_erased);
        REQUIRE(d.closes==1 && d.interrupts==1);
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice d; CaptureArbiter arbiter; const auto h=start(m,vs::SessionKind::Live);
        PcmCaptureLease lease(m,h,d,arbiter,true,kMaxCaptureBytes);
        REQUIRE(lease.start()==CaptureStatus::Ready);
        lease.finish_capture();
        REQUIRE(m.session_is_current(h) && d.closes==1);
    }
    {
        Clock c; vs::VoiceSessionModel m(c); FakeDevice first, second; CaptureArbiter arbiter;
        const auto asr=start(m); const auto live=start(m,vs::SessionKind::Live);
        PcmCaptureLease a(m,asr,first,arbiter,true);
        PcmCaptureLease b(m,live,second,arbiter,true,kMaxCaptureBytes);
        REQUIRE(a.start()==CaptureStatus::Ready);
        REQUIRE(b.start()==CaptureStatus::Denied && second.opens==0);
        a.cancel();
        // Logical revoke alone must not hand off hardware ownership.
        REQUIRE(b.start()==CaptureStatus::Denied && second.opens==0);
        PcmFrame frame; REQUIRE(a.next(frame)==CaptureStatus::Cancelled && first.closes==1);
        REQUIRE(b.start()==CaptureStatus::Ready && second.opens==1 && m.session_is_current(live));
        b.finish_capture();
    }
    std::cout << "PCM capture authorization, erased rejection, exact revocation, bounded budget and cancellation PASS\n";
}
