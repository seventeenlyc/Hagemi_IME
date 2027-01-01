#include "offline_live_session.hpp"
#include "live_receive_framer.hpp"
#include "offline_playback_driver.hpp"
#include "offline_live_capture_driver.hpp"
#include "offline_live_host.hpp"
#include <functional>
#include <cstdlib>
#include <iostream>
using namespace hagemi::live_runtime;
#define REQUIRE(e) do{if(!(e)){std::cerr<<"line "<<__LINE__<<": "<<#e<<"\n";std::exit(1);}}while(0)
struct Clock final:vs::IClock{
    std::uint64_t now=1000;
    std::uint64_t now_ms()const noexcept override{return now;}
};
static vs::SessionConfirmation prepare(vs::VoiceSessionModel& m){
    vs::SessionConfig cfg;cfg.kind=vs::SessionKind::Live;cfg.locale="zh-CN";
    cfg.max_duration_ms=20000;cfg.max_frames=128;
    vs::HostContext h;h.session_id="fixture";h.focus_id="fixture_focus";h.permission_epoch=1;h.revision=1;h.live_permission_granted=true;
    REQUIRE(m.configure(cfg)==vs::VoiceStatus::Ok);
    m.set_enabled(vs::SessionKind::Live,true);
    REQUIRE(m.update_host_context(h)==vs::VoiceStatus::Ok);
    vs::SessionConfirmation c;REQUIRE(m.request_confirmation(vs::SessionKind::Live,c)==vs::VoiceStatus::Ok);return c;
}
static vs::SyntheticAudioFrame meta(std::size_t n){return {vs::AudioEncoding::Pcm16Le,16000,1,16,n};}
constexpr auto ack=R"({"setupComplete":{}})";
constexpr auto audio=R"({"serverContent":{"modelTurn":{"role":"model","parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AQIDBA=="}}]}}})";
constexpr auto audio_second=R"({"serverContent":{"modelTurn":{"role":"model","parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"BQYHCA=="}}]}}})";
constexpr auto done=R"({"serverContent":{"generationComplete":true,"turnComplete":true,"interactionStatus":"IDLE"}})";
static void codec(){
    std::string wire;
    REQUIRE(setup_message("fixture-live",wire));
    const auto root=nlohmann::json::parse(wire);
    REQUIRE(root["setup"]["model"]=="models/fixture-live"&&root["setup"]["generationConfig"]["responseModalities"][0]=="AUDIO");
    REQUIRE(root["setup"]["realtimeInputConfig"]["automaticActivityDetection"]["disabled"]==true);
    REQUIRE(!root["setup"].contains("tools")&&!root["setup"].contains("sessionResumption"));
    REQUIRE(!setup_message("models/../bad",wire)&&wire.empty());
    REQUIRE(audio_message({1,2,3,4},wire));
    auto j=nlohmann::json::parse(wire);
    REQUIRE(j["realtimeInput"]["audio"]["data"]=="AQIDBA=="&&j["realtimeInput"]["audio"]["mimeType"]=="audio/pcm;rate=16000");
    REQUIRE(!audio_message({1},wire)&&wire.empty());
    REQUIRE(parse_server_message(ack).kind==EventKind::SetupComplete);
    auto e=parse_server_message(audio);
    REQUIRE(e.kind==EventKind::Content&&e.pcm==std::vector<std::uint8_t>({1,2,3,4}));
    REQUIRE(parse_server_message(done).turn_complete);
    auto nul=std::string(ack);nul.push_back('\0');nul+="{}";
    REQUIRE(parse_server_message(nul).kind==EventKind::Invalid);
    nul=audio;nul.push_back('\0');nul+="{}";
    REQUIRE(parse_server_message(nul).kind==EventKind::Invalid);
    REQUIRE(parse_server_message(R"({"usageMetadata":{"totalTokenCount":5}})").kind==EventKind::Usage);
    REQUIRE(parse_server_message(R"({"goAway":{"timeLeft":"10s"}})").kind==EventKind::GoAway);
    for(const auto* bad:{
       R"({"toolCall":{"functionCalls":[{"name":"do_bad"}]}})",
       R"({"setupComplete":{},"setupComplete":{}})",
       R"({"serverContent":{"modelTurn":{"parts":[{"text":"untrusted"}]}}})",
       R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=16000","data":"AQIDBA=="}}]}}})",
       R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AQIDBB=="}}]}}})",
       R"({"serverContent":{"turnComplete":"true"}})",
       R"({"serverContent":{"turnComplete":true,"interactionStatus":"IN_PROGRESS"}})"
    })REQUIRE(parse_server_message(bad).kind==EventKind::Invalid);
}
static void turn(OfflineLiveSession& s,const vs::SessionHandle& h,std::uint64_t seq,std::string& wire){
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Ok&&wire==kActivityStart);
    const std::vector<std::uint8_t> pcm(3200,0x01);
    REQUIRE(s.audio_frame(h,seq,meta(pcm.size()),pcm,wire)==LiveStatus::Ok);
    REQUIRE(s.end_turn(h,wire)==LiveStatus::Ok&&wire==kActivityEnd);
}
static void lifecycle(){
    Clock clock;vs::VoiceSessionModel model(clock);
    auto c=prepare(model);vs::SessionHandle h;std::string wire;
    OfflineLiveSession disabled(model);REQUIRE(disabled.start(c,"fixture-live",h,wire)==LiveStatus::Disabled);
    OfflineLiveSession s(model,true);
    REQUIRE(s.start(c,"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.phase()==LivePhase::AwaitSetup);
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Busy&&wire.empty());
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);auto first=s.current_generation();
    REQUIRE(s.server_message(h,first,audio)==LiveStatus::Ok);
    auto ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
    auto forged=*ticket;forged.pcm24k[0]^=1;REQUIRE(!s.can_play(forged));
    REQUIRE(!s.take_playback(h));REQUIRE(s.acknowledge_playback(*ticket)&&!s.can_play(*ticket));
    REQUIRE(s.server_message(h,first,done)==LiveStatus::Ok);
    turn(s,h,2,wire);auto second=s.current_generation();REQUIRE(second>first);
    REQUIRE(s.server_message(h,first,audio)==LiveStatus::Stale); // received on prior turn
    REQUIRE(!s.take_playback(h));
    REQUIRE(s.server_message(h,second,audio)==LiveStatus::Ok);
    ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
    REQUIRE(s.server_message(h,second,R"({"serverContent":{"interrupted":true}})")==LiveStatus::Interrupted);
    REQUIRE(!s.can_play(*ticket)&&!s.acknowledge_playback(*ticket));
    REQUIRE(s.server_message(h,second,audio)==LiveStatus::Interrupted&&!s.take_playback(h));
    REQUIRE(s.server_message(h,second,R"({"serverContent":{"turnComplete":true,"interactionStatus":"IDLE"}})")==LiveStatus::Interrupted);
    REQUIRE(s.phase()==LivePhase::Ready);
    turn(s,h,3,wire);auto third=s.current_generation();
    REQUIRE(s.server_message(h,third,audio)==LiveStatus::Ok);
    ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
    model.on_lock_screen();REQUIRE(!s.can_play(*ticket)&&s.phase()==LivePhase::Closed);
    REQUIRE(s.server_message(h,third,audio)==LiveStatus::Stale);
}
static void bounds(){
    Clock clock;vs::VoiceSessionModel model(clock);
    OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);auto gen=s.current_generation();
    const auto payload=detail::base64(std::vector<std::uint8_t>(kMaxOutputPartBytes,0x11));
    const std::string max_chunk=R"({"serverContent":{"modelTurn":{"parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":")"+payload+R"("}}]}}})";
    REQUIRE(parse_server_message(max_chunk).pcm.size()==kMaxOutputPartBytes);
    REQUIRE(s.server_message(h,gen,max_chunk)==LiveStatus::Ok);
    const auto ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
    for(unsigned i=1;i<10;++i)REQUIRE(s.server_message(h,gen,max_chunk)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,gen,max_chunk)==LiveStatus::OverBudget);
    REQUIRE(s.phase()==LivePhase::Closed&&!s.can_play(*ticket));
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);gen=s.current_generation();
    REQUIRE(s.server_message(h,gen,audio)==LiveStatus::Ok);
    auto nul=std::string(audio);nul.push_back('\0');nul+="{}";
    const auto outstanding=s.take_playback(h);REQUIRE(outstanding&&s.can_play(*outstanding));
    REQUIRE(s.server_message(h,gen,nul)==LiveStatus::Rejected&&!s.can_play(*outstanding));
    REQUIRE(!s.take_playback(h)&&s.phase()==LivePhase::Closed);
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);gen=s.current_generation();
    REQUIRE(s.server_message(h,gen,R"({"serverContent":{"interrupted":true}})")==LiveStatus::Interrupted);
    for(unsigned i=0;i<100;++i)REQUIRE(s.server_message(h,gen,max_chunk)==LiveStatus::Interrupted);
    REQUIRE(s.server_message(h,gen,max_chunk)==LiveStatus::OverBudget&&s.phase()==LivePhase::Closed);
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);gen=s.current_generation();
    REQUIRE(s.server_message(h,gen,R"({"serverContent":{"generationComplete":true}})")==LiveStatus::Ok);
    REQUIRE(s.server_message(h,gen,R"({"serverContent":{"generationComplete":true}})")==LiveStatus::OutOfOrder);
    REQUIRE(s.phase()==LivePhase::Closed);
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);gen=s.current_generation();
    REQUIRE(s.server_message(h,gen,audio)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,gen,done)==LiveStatus::Ok);
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Busy);
    const auto pending=s.take_playback(h);REQUIRE(pending);
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Busy);
    REQUIRE(s.acknowledge_playback(*pending));
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Ok);
}
static void abrupt_close(){
    Clock clock;vs::VoiceSessionModel model(clock);
    OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
    auto confirm=prepare(model);
    REQUIRE(s.start(confirm,"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);const auto gen=s.current_generation();
    REQUIRE(s.server_message(h,gen,audio)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,gen,audio)==LiveStatus::Ok);
    auto old_ticket=s.take_playback(h);REQUIRE(old_ticket&&s.can_play(*old_ticket));
    // Provider's abrupt close path carries no GoAway, even with queued PCM.
    clock.now+=100;
    REQUIRE(s.transport_closed(h)==LiveStatus::Closed);
    REQUIRE(!s.can_play(*old_ticket)&&!s.acknowledge_playback(*old_ticket));
    REQUIRE(!s.take_playback(h)&&s.phase()==LivePhase::Closed&&!model.indicators().live_active);
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Stale&&wire.empty());
    REQUIRE(s.server_message(h,gen,audio)==LiveStatus::Stale);
    vs::SessionHandle unused;
    // A consumed confirmation cannot restart a transport/microphone session.
    REQUIRE(s.start(confirm,"fixture-live",unused,wire)==LiveStatus::Disabled&&wire.empty());
    const auto old=h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);auto newgen=s.current_generation();
    REQUIRE(s.server_message(h,newgen,audio)==LiveStatus::Ok);
    auto current_ticket=s.take_playback(h);REQUIRE(current_ticket&&s.can_play(*current_ticket));
    // Old transport's delayed terminal callback cannot revoke this session.
    REQUIRE(s.transport_closed(old)==LiveStatus::Stale&&s.can_play(*current_ticket));
    // The local session has already expired by a simulated 120s inactivity
    // timeout; terminal cleanup is still exact and removes all PCM tickets.
    clock.now+=120000;
    REQUIRE(s.transport_closed(h)==LiveStatus::Closed);
    REQUIRE(s.phase()==LivePhase::Closed&&!s.can_play(*current_ticket));
    REQUIRE(!s.take_playback(h)&&s.transport_closed(h)==LiveStatus::Stale);
    REQUIRE(!model.indicators().mic_indicator_visible);
}
static void receive_fragments(){
    Clock clock;vs::VoiceSessionModel model(clock);
    OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    LiveReceiveFramer receiver(s,h,clock);
    const std::string_view setup(ack);
    REQUIRE(receiver.receive(ReceiveKind::TextFragment,0,setup.substr(0,5))==LiveStatus::Ok);
    REQUIRE(s.phase()==LivePhase::AwaitSetup);
    REQUIRE(receiver.receive(ReceiveKind::TextFinal,0,setup.substr(5))==LiveStatus::Ok);
    REQUIRE(s.phase()==LivePhase::Ready);
    turn(s,h,1,wire);const auto g=s.current_generation();
    const std::string_view payload(audio);
    REQUIRE(receiver.receive(ReceiveKind::BinaryFragment,g,payload.substr(0,21))==LiveStatus::Ok);
    REQUIRE(!s.take_playback(h));
    REQUIRE(receiver.receive(ReceiveKind::BinaryFinal,g,payload.substr(21))==LiveStatus::Ok);
    auto ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
    REQUIRE(receiver.receive(ReceiveKind::Close,g,{})==LiveStatus::Closed);
    REQUIRE(!s.can_play(*ticket)&&!s.take_playback(h)&&!model.indicators().live_active);
    REQUIRE(receiver.receive(ReceiveKind::TextFinal,g,audio)==LiveStatus::Stale);

    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer mixed(s,h,clock);
        REQUIRE(mixed.receive(ReceiveKind::TextFragment,0,setup.substr(0,4))==LiveStatus::Ok);
        REQUIRE(mixed.receive(ReceiveKind::BinaryFinal,0,setup.substr(4))==LiveStatus::Rejected);
        REQUIRE(s.phase()==LivePhase::Closed);
    }
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer timed(s,h,clock);
        REQUIRE(timed.receive(ReceiveKind::TextFragment,0,setup.substr(0,4))==LiveStatus::Ok);
        clock.now+=kMaxPartialMessageMs;
        REQUIRE(timed.tick()==LiveStatus::Closed&&s.phase()==LivePhase::Closed);
    }
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer too_many(s,h,clock);
        for(std::size_t i=0;i<kMaxReceiveFragments;++i)
            REQUIRE(too_many.receive(ReceiveKind::TextFragment,0,{})==LiveStatus::Ok);
        REQUIRE(too_many.receive(ReceiveKind::TextFinal,0,ack)==LiveStatus::OverBudget);
    }
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer too_large(s,h,clock);
        REQUIRE(too_large.receive(ReceiveKind::BinaryFragment,0,std::string(kMaxJsonBytes,'x'))==LiveStatus::Ok);
        REQUIRE(too_large.receive(ReceiveKind::BinaryFinal,0,"x")==LiveStatus::OverBudget);
    }
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer nul(s,h,clock);
        REQUIRE(nul.receive(ReceiveKind::TextFragment,0,setup.substr(0,4))==LiveStatus::Ok);
        REQUIRE(nul.receive(ReceiveKind::TextFinal,0,std::string_view("\0extra",6))==LiveStatus::Rejected);
    }
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer idle(s,h,clock);
        REQUIRE(idle.receive(ReceiveKind::TextFinal,0,ack)==LiveStatus::Ok);
        clock.now+=120000;
        REQUIRE(idle.tick()==LiveStatus::Closed&&s.phase()==LivePhase::Closed);
    }
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    {
        LiveReceiveFramer stale(s,h,clock);
        REQUIRE(stale.receive(ReceiveKind::TextFinal,0,ack)==LiveStatus::Ok);
        turn(s,h,1,wire);const auto oldgen=s.current_generation();
        REQUIRE(stale.receive(ReceiveKind::TextFragment,oldgen,payload.substr(0,21))==LiveStatus::Ok);
        // Test driver injects turn completion before the fragment completes.
        // In real operation the trusted socket driver preserves order.
        REQUIRE(s.server_message(h,oldgen,done)==LiveStatus::Ok);
        turn(s,h,2,wire);const auto newgen=s.current_generation();
        REQUIRE(stale.receive(ReceiveKind::TextFinal,newgen,payload.substr(21))==LiveStatus::Stale);
        REQUIRE(!s.take_playback(h));
        REQUIRE(stale.receive(ReceiveKind::TextFinal,newgen,audio)==LiveStatus::Ok);
        REQUIRE(s.take_playback(h));
    }
}
static void receive_terminal_regressions(){
    {
        Clock clock;vs::VoiceSessionModel model(clock);
        OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
        REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
        LiveReceiveFramer receiver(s,h,clock);
        for(std::size_t i=0;i+1<kMaxReceiveFragments;++i)
            REQUIRE(receiver.receive(ReceiveKind::TextFragment,0,{})==LiveStatus::Ok);
        REQUIRE(receiver.receive(ReceiveKind::TextFinal,0,ack)==LiveStatus::Ok);
        REQUIRE(s.phase()==LivePhase::Ready);
        turn(s,h,1,wire);const auto g=s.current_generation();
        REQUIRE(receiver.receive(ReceiveKind::BinaryFinal,g,audio)==LiveStatus::Ok);
        REQUIRE(receiver.receive(ReceiveKind::BinaryFinal,g,audio)==LiveStatus::Ok);
        auto ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
        REQUIRE(receiver.receive(ReceiveKind::Fault,g,{})==LiveStatus::Closed);
        REQUIRE(!s.can_play(*ticket)&&!s.take_playback(h)&&s.phase()==LivePhase::Closed);
        REQUIRE(receiver.receive(ReceiveKind::Fault,g,{})==LiveStatus::Stale);
    }
    {
        Clock clock;vs::VoiceSessionModel model(clock);
        OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
        REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
        LiveReceiveFramer receiver(s,h,clock);
        REQUIRE(receiver.receive(ReceiveKind::TextFragment,0,"{")==LiveStatus::Ok);
        --clock.now;
        REQUIRE(receiver.tick()==LiveStatus::Closed&&s.phase()==LivePhase::Closed);
    }
    {
        Clock clock;vs::VoiceSessionModel model(clock);
        OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
        REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
        std::optional<PlaybackTicket> ticket;
        {
            LiveReceiveFramer old(s,h,clock);
            REQUIRE(old.receive(ReceiveKind::TextFragment,0,"{")==LiveStatus::Ok);
            REQUIRE(s.transport_closed(h)==LiveStatus::Closed);
            REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
            REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
            turn(s,h,1,wire);const auto g=s.current_generation();
            REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
            ticket=s.take_playback(h);REQUIRE(ticket&&s.can_play(*ticket));
        }
        REQUIRE(ticket&&s.can_play(*ticket));
        REQUIRE(s.acknowledge_playback(*ticket));
    }
    {
        Clock clock;vs::VoiceSessionModel model(clock);
        OfflineLiveSession s(model,true);std::string wire;vs::SessionHandle h;
        REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
        LiveReceiveFramer receiver(s,h,clock);
        // Oversized input with NUL still fails on the size gate first.
        std::string oversized(kMaxJsonBytes+1,'x');oversized.back()='\0';
        REQUIRE(receiver.receive(ReceiveKind::BinaryFinal,0,oversized)==LiveStatus::OverBudget);
    }
}
struct FakePlayback final:IOfflinePlaybackSink {
    std::vector<std::uint8_t> pending;
    unsigned starts=0,polls=0,aborts=0,completed=0;
    bool allow=true;SinkProgress progress=SinkProgress::Pending;
    std::function<void()> on_begin,on_poll;
    bool begin_pcm24k(const std::vector<std::uint8_t>& pcm)override{
        REQUIRE(pending.empty());++starts;pending=pcm;
        if(on_begin)on_begin();
        return allow;
    }
    SinkProgress poll()override{
        REQUIRE(!pending.empty());++polls;
        if(on_poll)on_poll();
        if(progress==SinkProgress::Complete){wipe_audio(pending);++completed;}
        return progress;
    }
    void abort()noexcept override{++aborts;wipe_audio(pending);}
};
static void playback_driver(){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    {
        OfflinePlaybackDriver disabled(s,h);
        REQUIRE(disabled.tick()==PlaybackProgress::Disabled);
        disabled.close();
        REQUIRE(s.transport_current(h));
    }
    auto fake=std::make_unique<FakePlayback>();auto* sink=fake.get();
    OfflinePlaybackDriver driver(s,h,std::move(fake));
    REQUIRE(driver.tick()==PlaybackProgress::Idle&&sink->starts==0);
    turn(s,h,1,wire);auto g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,g,audio_second)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,g,done)==LiveStatus::Ok);
    REQUIRE(driver.tick()==PlaybackProgress::InFlight&&sink->starts==1);
    REQUIRE(sink->pending==std::vector<std::uint8_t>({1,2,3,4}));
    REQUIRE(driver.tick()==PlaybackProgress::InFlight&&sink->polls==1);
    REQUIRE(s.begin_turn(h,wire)==LiveStatus::Busy);
    sink->progress=SinkProgress::Complete;
    REQUIRE(driver.tick()==PlaybackProgress::Played&&sink->completed==1);
    REQUIRE(driver.tick()==PlaybackProgress::InFlight&&sink->starts==2);
    REQUIRE(sink->pending==std::vector<std::uint8_t>({5,6,7,8}));
    REQUIRE(driver.tick()==PlaybackProgress::Played&&sink->completed==2);
    REQUIRE(driver.tick()==PlaybackProgress::Idle);
    turn(s,h,2,wire);g=s.current_generation();sink->progress=SinkProgress::Pending;
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    REQUIRE(driver.tick()==PlaybackProgress::InFlight);
    REQUIRE(s.server_message(h,g,R"({"serverContent":{"interrupted":true}})")==LiveStatus::Interrupted);
    REQUIRE(driver.tick()==PlaybackProgress::Revoked&&sink->aborts==1&&sink->pending.empty());
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Interrupted);
    REQUIRE(driver.tick()==PlaybackProgress::Idle);
    REQUIRE(s.server_message(h,g,R"({"serverContent":{"turnComplete":true}})")==LiveStatus::Interrupted);
    turn(s,h,3,wire);g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    REQUIRE(driver.tick()==PlaybackProgress::InFlight);
    model.on_lock_screen();
    REQUIRE(driver.tick()==PlaybackProgress::Closed&&sink->aborts==2&&sink->pending.empty());
    REQUIRE(driver.tick()==PlaybackProgress::Closed);
}
static void playback_races(bool during_begin){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);auto g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    auto fake=std::make_unique<FakePlayback>();auto* sink=fake.get();
    OfflinePlaybackDriver driver(s,h,std::move(fake));
    auto interrupt=[&]{REQUIRE(s.server_message(h,g,R"({"serverContent":{"interrupted":true,"turnComplete":true}})")==LiveStatus::Interrupted);};
    if(during_begin)sink->on_begin=interrupt;
    else{
        REQUIRE(driver.tick()==PlaybackProgress::InFlight);
        sink->on_poll=interrupt;sink->progress=SinkProgress::Complete;
    }
    REQUIRE(driver.tick()==PlaybackProgress::Revoked&&sink->aborts==1&&sink->pending.empty());
    sink->on_begin={};sink->on_poll={};
    // The former ticket was never acknowledged into the newer turn.
    turn(s,h,2,wire);g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    REQUIRE(driver.tick()==PlaybackProgress::InFlight);
    driver.close();REQUIRE(s.phase()==LivePhase::Closed&&sink->pending.empty());
}
static void playback_fault_and_old_owner(){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);auto g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    auto fake=std::make_unique<FakePlayback>();auto* sink=fake.get();
    OfflinePlaybackDriver driver(s,h,std::move(fake));
    REQUIRE(driver.tick()==PlaybackProgress::InFlight);
    sink->progress=SinkProgress::Fault;
    REQUIRE(driver.tick()==PlaybackProgress::Fault&&sink->aborts==1&&s.phase()==LivePhase::Closed);
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    auto old_fake=std::make_unique<FakePlayback>();auto* old_sink=old_fake.get();
    OfflinePlaybackDriver old(s,h,std::move(old_fake));
    REQUIRE(old.tick()==PlaybackProgress::InFlight);
    REQUIRE(s.transport_closed(h)==LiveStatus::Closed);
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    REQUIRE(old.tick()==PlaybackProgress::Closed&&old_sink->aborts==1);
    REQUIRE(s.transport_current(h));
    auto current=s.take_playback(h);REQUIRE(current&&s.can_play(*current));
}
static void playback_begin_failure(bool throws){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);const auto g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    auto fake=std::make_unique<FakePlayback>();auto* sink=fake.get();
    OfflinePlaybackDriver driver(s,h,std::move(fake));
    if(throws)sink->on_begin=[] {throw 1;};else sink->allow=false;
    REQUIRE(driver.tick()==PlaybackProgress::Fault);
    REQUIRE(sink->starts==1&&sink->aborts==1&&sink->pending.empty());
    REQUIRE(s.phase()==LivePhase::Closed&&!s.take_playback(h));
}
static void playback_poll_exception(){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    std::string wire;vs::SessionHandle h;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    turn(s,h,1,wire);const auto g=s.current_generation();
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    auto fake=std::make_unique<FakePlayback>();auto* sink=fake.get();
    OfflinePlaybackDriver driver(s,h,std::move(fake));
    REQUIRE(driver.tick()==PlaybackProgress::InFlight);
    sink->on_poll=[] {throw 1;};
    REQUIRE(driver.tick()==PlaybackProgress::Fault);
    REQUIRE(sink->starts==1&&sink->polls==1&&sink->aborts==1);
    REQUIRE(sink->pending.empty()&&s.phase()==LivePhase::Closed);
    REQUIRE(driver.tick()==PlaybackProgress::Closed&&!s.take_playback(h));
}
struct LiveCaptureFixture final:vc::ICaptureDevice{
    unsigned opens=0,reads=0,closes=0;
    bool open_ok=true,fault=false,timeout_first=true;
    std::function<void()> on_read;
    std::vector<std::uint8_t> bytes{1,2,3,4};
    bool open()override{++opens;return open_ok;}
    vc::ReadStatus read(vc::PcmFrame& frame,std::uint32_t wait)override{
        REQUIRE(wait==vc::kReadWaitMs);
        ++reads;if(on_read)on_read();
        if(fault)return vc::ReadStatus::Fault;
        if(timeout_first&&reads==1)return vc::ReadStatus::Timeout;
        std::copy(bytes.begin(),bytes.end(),frame.writable_data());
        REQUIRE(frame.set_size(bytes.size()));return vc::ReadStatus::Frame;
    }
    void close()noexcept override{++closes;}
    void interrupt()noexcept override{}
};
static void capture_to_playback(bool exhaust){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    std::string wire;vs::SessionHandle h;vc::CaptureArbiter arbiter;LiveCaptureFixture device;
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    {
        OfflineLiveCaptureDriver capture(s,model,h,device,arbiter,true);
        REQUIRE(capture.start(wire,true)==vc::CaptureStatus::Ready&&wire==kActivityStart);
        REQUIRE(capture.pump(wire)==vc::CaptureStatus::Timeout&&wire.empty());
        if(exhaust)device.bytes.assign(3200,0x41);
        const auto count=exhaust?50u:2u;
        for(unsigned i=0;i<count;++i){
            if(!exhaust&&i==1)device.bytes={5,6,7,8};
            REQUIRE(capture.pump(wire)==vc::CaptureStatus::Frame);
            auto j=nlohmann::json::parse(wire);
            REQUIRE(j["realtimeInput"]["audio"]["mimeType"]=="audio/pcm;rate=16000");
            REQUIRE(j["realtimeInput"]["audio"]["data"]==detail::base64(device.bytes));
            if(!exhaust)REQUIRE(j["realtimeInput"]["audio"]["data"]==(i==0?"AQIDBA==":"BQYHCA=="));
        }
        if(exhaust){
            REQUIRE(capture.pump(wire)==vc::CaptureStatus::Exhausted&&wire.empty()&&device.closes==1);
            REQUIRE(s.phase()==LivePhase::Sending);
        }
        REQUIRE(capture.finish(wire)==LiveStatus::Ok&&wire==kActivityEnd&&device.closes==1);
        REQUIRE(capture.finish(wire)==LiveStatus::Stale&&wire.empty());
    }
    // Successful capture destruction must not revoke the receiving session.
    auto g=s.current_generation();REQUIRE(g==1&&s.phase()==LivePhase::Receiving);
    REQUIRE(s.server_message(h,g,audio)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,g,done)==LiveStatus::Ok);
    auto fake=std::make_unique<FakePlayback>();auto* sink=fake.get();
    OfflinePlaybackDriver playback(s,h,std::move(fake));
    REQUIRE(playback.tick()==PlaybackProgress::InFlight);
    REQUIRE(sink->pending==std::vector<std::uint8_t>({1,2,3,4}));
    sink->progress=SinkProgress::Complete;
    REQUIRE(playback.tick()==PlaybackProgress::Played&&sink->completed==1);
    REQUIRE(playback.tick()==PlaybackProgress::Idle&&device.closes==1);
}
static void capture_denials(){
    for(unsigned mode=0;mode<8;++mode){
        Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
        std::string wire;vs::SessionHandle h;vc::CaptureArbiter arbiter;LiveCaptureFixture device;
        REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
        if(mode!=2)REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
        device.open_ok=mode!=3;device.fault=mode==4;device.timeout_first=false;
        if(mode==5)device.on_read=[&]{model.on_lock_screen();};
        OfflineLiveCaptureDriver c(s,model,h,device,arbiter,mode!=0);
        auto status=c.start(wire,mode!=1);
        if(mode<=2)REQUIRE(status==vc::CaptureStatus::Denied&&wire.empty()&&device.opens==0);
        else if(mode==3)REQUIRE(status==vc::CaptureStatus::Fault&&wire.empty()&&device.closes==1);
        else{
            REQUIRE(status==vc::CaptureStatus::Ready&&wire==kActivityStart);
            if(mode==4)REQUIRE(c.pump(wire)==vc::CaptureStatus::Fault&&wire.empty());
            if(mode==5)REQUIRE(c.pump(wire)==vc::CaptureStatus::Cancelled&&wire.empty());
            if(mode==6)REQUIRE(c.finish(wire)==LiveStatus::OutOfOrder&&wire.empty());
            if(mode==7){REQUIRE(c.pump(wire)==vc::CaptureStatus::Frame);c.cancel();}
            REQUIRE(device.closes==1&&s.phase()==LivePhase::Closed);
        }
        REQUIRE(c.finish(wire)==LiveStatus::Stale&&wire.empty());
        REQUIRE(c.start(wire,true)==vc::CaptureStatus::Denied&&wire.empty());
    }
}
struct TransportFixture final:IOfflineLiveTransport{
    struct Event{ReceiveKind kind;std::uint64_t gen;std::string wire;};
    std::deque<Event> events;
    std::vector<std::pair<std::uint64_t,std::string>> sent;
    std::function<void()> on_send,on_poll;
    unsigned closes=0,polls=0;
    bool send_ok=true,oversize=false;
    bool send_text(std::string_view wire,std::uint64_t gen)override{
        sent.emplace_back(gen,std::string(wire));
        if(on_send)on_send();
        return send_ok;
    }
    OfflineReceiveProgress poll(OfflineReceiveFrame& out)override{
        ++polls;if(on_poll)on_poll();
        if(oversize){out.size=out.bytes.size()+1;return OfflineReceiveProgress::Frame;}
        if(events.empty())return OfflineReceiveProgress::Idle;
        const auto e=events.front();events.pop_front();
        REQUIRE(e.wire.size()<=out.bytes.size());
        out.kind=e.kind;out.observed_generation=e.gen;out.size=e.wire.size();
        std::copy(e.wire.begin(),e.wire.end(),out.bytes.begin());
        return OfflineReceiveProgress::Frame;
    }
    void close()noexcept override{++closes;events.clear();}
};
struct HostSink final:IOfflinePlaybackSink{
    explicit HostSink(FakePlayback& state):s(state){}
    bool begin_pcm24k(const std::vector<std::uint8_t>& pcm)override{return s.begin_pcm24k(pcm);}
    SinkProgress poll()override{return s.poll();}
    void abort()noexcept override{s.abort();}
    FakePlayback& s;
};
static void host_roundtrip(){
    Clock clock;vs::VoiceSessionModel model(clock);vc::CaptureArbiter arbiter;LiveCaptureFixture device;
    FakePlayback sink;
    auto tx=std::make_unique<TransportFixture>();auto* t=tx.get();
    OfflineLiveHost host(model,clock,device,arbiter,std::move(tx),std::make_unique<HostSink>(sink),true);
    REQUIRE(host.start(prepare(model),"fixture-live",true)==LiveStatus::Ok);
    REQUIRE(t->sent.size()==1&&t->sent[0].first==0);
    REQUIRE(nlohmann::json::parse(t->sent[0].second)["setup"]["model"]=="models/fixture-live");
    REQUIRE(host.begin_capture()==vc::CaptureStatus::Denied&&device.opens==0);
    t->events.push_back({ReceiveKind::TextFragment,0,"{\"setup"});
    t->events.push_back({ReceiveKind::TextFinal,0,"Complete\":{}}"});
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.begin_capture()==vc::CaptureStatus::Denied);
    REQUIRE(host.receive_once()==LiveStatus::Ok);
    REQUIRE(host.tick()==PlaybackProgress::Idle&&device.opens==0);
    REQUIRE(host.begin_capture()==vc::CaptureStatus::Ready&&device.opens==1);
    REQUIRE(t->sent.size()==2&&t->sent[1].first==1&&t->sent[1].second==kActivityStart);
    REQUIRE(host.capture_once()==vc::CaptureStatus::Timeout&&t->sent.size()==2);
    REQUIRE(host.capture_once()==vc::CaptureStatus::Frame&&t->sent.size()==3);
    REQUIRE(nlohmann::json::parse(t->sent.back().second)["realtimeInput"]["audio"]["data"]=="AQIDBA==");
    device.bytes={5,6,7,8};
    REQUIRE(host.capture_once()==vc::CaptureStatus::Frame);
    REQUIRE(nlohmann::json::parse(t->sent.back().second)["realtimeInput"]["audio"]["data"]=="BQYHCA==");
    t->on_send=[&]{REQUIRE(device.closes==1);};
    REQUIRE(host.finish_capture()==LiveStatus::Ok&&t->sent.size()==5&&t->sent.back().second==kActivityEnd);
    REQUIRE(host.finish_capture()==LiveStatus::Stale&&t->sent.size()==5);
    REQUIRE(host.capture_once()==vc::CaptureStatus::Denied&&t->sent.size()==5);
    REQUIRE(host.begin_capture()==vc::CaptureStatus::Denied);
    t->events.push_back({ReceiveKind::TextFinal,0,audio}); // stale receipt, never retag
    REQUIRE(host.receive_once()==LiveStatus::Stale&&host.tick()==PlaybackProgress::Idle);
    const std::string a=audio;
    t->events.push_back({ReceiveKind::BinaryFragment,1,a.substr(0,30)});
    t->events.push_back({ReceiveKind::BinaryFinal,1,a.substr(30)});
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.tick()==PlaybackProgress::Idle);
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.tick()==PlaybackProgress::InFlight);
    REQUIRE(sink.pending==std::vector<std::uint8_t>({1,2,3,4}));
    t->events.push_back({ReceiveKind::TextFinal,1,audio_second});
    t->events.push_back({ReceiveKind::TextFinal,1,done});
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.receive_once()==LiveStatus::Ok);
    sink.progress=SinkProgress::Complete;
    REQUIRE(host.tick()==PlaybackProgress::Played&&sink.completed==1);
    REQUIRE(host.tick()==PlaybackProgress::InFlight&&sink.pending==std::vector<std::uint8_t>({5,6,7,8}));
    REQUIRE(host.tick()==PlaybackProgress::Played&&sink.completed==2);
    REQUIRE(host.tick()==PlaybackProgress::Idle&&t->sent.size()==5);
    host.close();host.close();REQUIRE(t->closes==1&&device.closes==1);
}
static void host_exhaustion(){
    Clock clock;vs::VoiceSessionModel model(clock);vc::CaptureArbiter arbiter;LiveCaptureFixture device;
    FakePlayback sink;auto tx=std::make_unique<TransportFixture>();auto* t=tx.get();
    OfflineLiveHost host(model,clock,device,arbiter,std::move(tx),std::make_unique<HostSink>(sink),true);
    REQUIRE(host.start(prepare(model),"fixture-live",true)==LiveStatus::Ok);
    t->events.push_back({ReceiveKind::TextFinal,0,ack});
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.begin_capture()==vc::CaptureStatus::Ready);
    device.timeout_first=false;device.bytes.assign(3200,0x41);
    for(unsigned i=0;i<50;++i)REQUIRE(host.capture_once()==vc::CaptureStatus::Frame);
    REQUIRE(t->sent.size()==52);
    REQUIRE(host.capture_once()==vc::CaptureStatus::Exhausted&&device.closes==1);
    REQUIRE(host.capture_once()==vc::CaptureStatus::Exhausted&&t->sent.size()==52);
    REQUIRE(host.finish_capture()==LiveStatus::Ok&&t->sent.size()==53&&t->sent.back().second==kActivityEnd);
    host.close();REQUIRE(t->closes==1&&device.closes==1);
}
static void host_terminal_cases(){
    for(unsigned mode=0;mode<12;++mode){
        Clock clock;vs::VoiceSessionModel model(clock);vc::CaptureArbiter arbiter;LiveCaptureFixture device;
        FakePlayback sink;auto tx=std::make_unique<TransportFixture>();auto* t=tx.get();
        OfflineLiveHost host(model,clock,device,arbiter,std::move(tx),std::make_unique<HostSink>(sink),mode!=0);
        if(mode==2)t->send_ok=false;
        if(mode==3)t->on_send=[&]{model.on_lock_screen();};
        const auto started=host.start(prepare(model),"fixture-live",mode!=1);
        if(mode<2){
            REQUIRE(started==LiveStatus::Disabled&&t->sent.empty()&&device.opens==0);
            host.close();REQUIRE(t->closes==0);continue;
        }
        if(mode==2||mode==3){
            REQUIRE(started==LiveStatus::Closed&&t->closes==1&&device.opens==0);continue;
        }
        REQUIRE(started==LiveStatus::Ok);
        t->events.push_back({ReceiveKind::TextFinal,0,ack});
        REQUIRE(host.receive_once()==LiveStatus::Ok);
        REQUIRE(host.begin_capture()==vc::CaptureStatus::Ready);
        device.timeout_first=false;
        if(mode==4){clock.now+=20000;REQUIRE(host.tick()==PlaybackProgress::Closed);}
        if(mode==5){device.on_read=[&]{clock.now+=20000;};REQUIRE(host.capture_once()==vc::CaptureStatus::Cancelled);}
        if(mode==6){t->on_send=[&]{model.on_lock_screen();};REQUIRE(host.capture_once()==vc::CaptureStatus::Cancelled);}
        if(mode==7){t->oversize=true;REQUIRE(host.receive_once()==LiveStatus::Rejected);}
        if(mode==8){t->events.push_back({ReceiveKind::Close,1,{}});REQUIRE(host.receive_once()==LiveStatus::Closed);}
        if(mode==9){t->events.push_back({ReceiveKind::TextFragment,1,"{"});REQUIRE(host.receive_once()==LiveStatus::Ok);clock.now+=2000;REQUIRE(host.tick()==PlaybackProgress::Closed);}
        if(mode>=10){
            REQUIRE(host.capture_once()==vc::CaptureStatus::Frame);
            REQUIRE(host.finish_capture()==LiveStatus::Ok);
            t->events.push_back({ReceiveKind::TextFinal,1,audio});
            REQUIRE(host.receive_once()==LiveStatus::Ok&&host.tick()==PlaybackProgress::InFlight);
            if(mode==10){
                t->events.push_back({ReceiveKind::TextFinal,1,R"({"serverContent":{"interrupted":true,"turnComplete":true}})"});
                REQUIRE(host.receive_once()==LiveStatus::Interrupted&&sink.aborts==1&&sink.pending.empty());
                host.close();
            }else{
                t->on_poll=[&]{model.on_lock_screen();};
                t->events.push_back({ReceiveKind::TextFinal,1,audio_second});
                REQUIRE(host.receive_once()==LiveStatus::Closed&&sink.aborts==1&&sink.pending.empty());
            }
        }
        REQUIRE(device.closes==1&&t->closes==1);
        const auto count=t->sent.size();const auto polls=t->polls;
        REQUIRE(host.receive_once()==LiveStatus::Closed&&host.tick()==PlaybackProgress::Closed);
        REQUIRE(host.capture_once()==vc::CaptureStatus::Denied&&host.finish_capture()==LiveStatus::Stale);
        host.close();REQUIRE(t->sent.size()==count&&t->polls==polls&&t->closes==1);
    }
}
static void capture_old_owner(){
    Clock clock;vs::VoiceSessionModel model(clock);OfflineLiveSession s(model,true);
    vc::CaptureArbiter arbiter;LiveCaptureFixture device;
    vs::SessionHandle old_h,h;std::string wire;
    REQUIRE(s.start(prepare(model),"fixture-live",old_h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(old_h,0,ack)==LiveStatus::Ok);
    auto old=std::make_unique<OfflineLiveCaptureDriver>(s,model,old_h,device,arbiter,true);
    REQUIRE(old->start(wire,true)==vc::CaptureStatus::Ready);
    REQUIRE(s.transport_closed(old_h)==LiveStatus::Closed);
    REQUIRE(s.start(prepare(model),"fixture-live",h,wire)==LiveStatus::Ok);
    REQUIRE(s.server_message(h,0,ack)==LiveStatus::Ok);
    old.reset();
    REQUIRE(s.transport_current(h)&&device.closes==1);
    OfflineLiveCaptureDriver next(s,model,h,device,arbiter,true);
    REQUIRE(next.start(wire,true)==vc::CaptureStatus::Ready);
    REQUIRE(device.opens==2);
    next.cancel();
}
static void host_settings_revoke(bool playback){
    Clock clock;vs::VoiceSessionModel model(clock,vs::VoiceAuthorityMode::SettingsBoundOfflineFixture);
    vc::CaptureArbiter arbiter;LiveCaptureFixture device;FakePlayback sink;
    vs::VoiceSettingsPublication p;p.source_instance=7;p.generation=1;p.expires_at_ms=6000;p.load_ok=true;
    p.settings.ai_features_enabled=true;p.settings.cloud_calls_enabled=true;p.settings.live_companion_enabled=true;
    p.settings.provider=hagemi::app_settings::ProviderChoice::GeminiApi;p.settings.model_id="models/fixture-live";
    REQUIRE(model.publish_settings(p)==vs::VoiceStatus::Ok);
    const auto confirm=prepare(model);
    {
        auto tx=std::make_unique<TransportFixture>();auto* t=tx.get();
        OfflineLiveHost denied(model,clock,device,arbiter,std::move(tx),std::make_unique<HostSink>(sink),true);
        REQUIRE(denied.start(confirm,"fixture-other",true)==LiveStatus::Disabled&&t->sent.empty()&&device.opens==0);
    }
    auto tx=std::make_unique<TransportFixture>();auto* t=tx.get();
    OfflineLiveHost host(model,clock,device,arbiter,std::move(tx),std::make_unique<HostSink>(sink),true);
    REQUIRE(host.start(confirm,"fixture-live",true)==LiveStatus::Ok);
    t->events.push_back({ReceiveKind::TextFinal,0,ack});
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.begin_capture()==vc::CaptureStatus::Ready);
    device.timeout_first=false;
    REQUIRE(host.capture_once()==vc::CaptureStatus::Frame);
    if(playback){
        REQUIRE(host.finish_capture()==LiveStatus::Ok);
        t->events.push_back({ReceiveKind::TextFinal,1,audio});
        REQUIRE(host.receive_once()==LiveStatus::Ok&&host.tick()==PlaybackProgress::InFlight);
        REQUIRE(!sink.pending.empty());
        p.generation=2;p.settings.live_companion_enabled=false;
        REQUIRE(model.publish_settings(p)==vs::VoiceStatus::Ok);
    }else clock.now=6000;
    const auto sent=t->sent.size();
    REQUIRE(host.tick()==PlaybackProgress::Closed&&device.closes==1&&t->closes==1);
    REQUIRE(sink.pending.empty()&&sink.aborts==(playback?1u:0u));
    REQUIRE(host.capture_once()==vc::CaptureStatus::Denied&&t->sent.size()==sent);
}
static void host_transport_exceptions(bool during_send){
    Clock clock;vs::VoiceSessionModel model(clock);vc::CaptureArbiter arbiter;LiveCaptureFixture device;
    FakePlayback sink;auto tx=std::make_unique<TransportFixture>();auto* t=tx.get();
    OfflineLiveHost host(model,clock,device,arbiter,std::move(tx),std::make_unique<HostSink>(sink),true);
    REQUIRE(host.start(prepare(model),"fixture-live",true)==LiveStatus::Ok);
    t->events.push_back({ReceiveKind::TextFinal,0,ack});
    REQUIRE(host.receive_once()==LiveStatus::Ok&&host.begin_capture()==vc::CaptureStatus::Ready);
    device.timeout_first=false;
    if(during_send){
        t->on_send=[] {throw 1;};
        REQUIRE(host.capture_once()==vc::CaptureStatus::Fault);
    }else{
        REQUIRE(host.capture_once()==vc::CaptureStatus::Frame&&host.finish_capture()==LiveStatus::Ok);
        t->events.push_back({ReceiveKind::TextFinal,1,audio});
        REQUIRE(host.receive_once()==LiveStatus::Ok&&host.tick()==PlaybackProgress::InFlight);
        t->on_poll=[] {throw 1;};
        REQUIRE(host.receive_once()==LiveStatus::Rejected&&sink.aborts==1&&sink.pending.empty());
    }
    REQUIRE(device.closes==1&&t->closes==1);
    host.close();REQUIRE(t->closes==1&&device.closes==1);
}
int main(){host_settings_revoke(false);host_settings_revoke(true);host_transport_exceptions(false);host_transport_exceptions(true);host_roundtrip();host_exhaustion();host_terminal_cases();capture_old_owner();capture_to_playback(false);capture_to_playback(true);capture_denials();codec();lifecycle();bounds();abrupt_close();receive_fragments();receive_terminal_regressions();playback_driver();playback_races(true);playback_races(false);playback_fault_and_old_owner();playback_begin_failure(false);playback_begin_failure(true);playback_poll_exception();std::cout<<"offline Live wire, authorization, bounded playback and interruption PASS\n";}
