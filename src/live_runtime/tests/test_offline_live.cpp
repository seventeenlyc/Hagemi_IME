#include "offline_live_session.hpp"
#include "live_receive_framer.hpp"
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
int main(){codec();lifecycle();bounds();abrupt_close();receive_fragments();receive_terminal_regressions();std::cout<<"offline Live wire, authorization, bounded playback and interruption PASS\n";}
