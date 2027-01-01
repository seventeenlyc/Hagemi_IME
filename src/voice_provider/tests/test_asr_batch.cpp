#include "offline_asr_capture_driver.hpp"
#include "offline_voice_host.hpp"
#include "offline_agent_voice_owner.hpp"
#include "live_runtime/offline_live_capture_driver.hpp"
#include <functional>
#include <deque>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <thread>
using namespace hagemi::voice_provider;

#define REQUIRE(e) do { if (!(e)) { std::cerr << "line " << __LINE__ << ": " << #e << "\n"; std::exit(1); } } while (0)

struct Clock final : vs::IClock {
    std::atomic<std::uint64_t> now{1000};
    std::uint64_t now_ms() const noexcept override { return now.load(); }
};
static vs::SessionConfirmation prepare(vs::VoiceSessionModel& model, std::size_t max_frames=128) {
    vs::SessionConfig config;
    config.kind=vs::SessionKind::Asr; config.locale="zh-CN"; config.max_frames=max_frames;
    config.max_duration_ms=10000;
    vs::HostContext host;
    host.session_id="fixture"; host.focus_id="fixture_focus";host.permission_epoch=1;host.revision=1;
    host.asr_permission_granted=true;
    REQUIRE(model.configure(config)==vs::VoiceStatus::Ok);
    model.set_enabled(vs::SessionKind::Asr,true);
    REQUIRE(model.update_host_context(host)==vs::VoiceStatus::Ok);
    vs::SessionConfirmation confirm;
    REQUIRE(model.request_confirmation(vs::SessionKind::Asr,confirm)==vs::VoiceStatus::Ok);
    return confirm;
}
static vs::SyntheticAudioFrame meta(std::size_t bytes) {
    return {vs::AudioEncoding::Pcm16Le,16000,1,16,bytes};
}
static ph::HttpResponse transcript_response() {
    ph::HttpResponse r;
    r.http_status=200;
    r.body=R"({"candidates":[{"content":{"role":"model","parts":[{"text":"合成语音测试"}]},"finishReason":"STOP"}]})";
    return r;
}
static std::vector<std::uint8_t> decode_b64(const std::string& encoded) {
    const std::string alphabet="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    REQUIRE(encoded.size()%4==0);
    std::vector<std::uint8_t> bytes;
    for (std::size_t i=0;i<encoded.size();i+=4) {
        const auto digit=[&](std::size_t j) {
            if (encoded[j]=='=') return std::size_t(0);
            const auto k=alphabet.find(encoded[j]); REQUIRE(k!=std::string::npos);return k;
        };
        const auto v=(digit(i)<<18)|(digit(i+1)<<12)|(digit(i+2)<<6)|digit(i+3);
        bytes.push_back(static_cast<std::uint8_t>(v>>16));
        if (encoded[i+2]!='=') bytes.push_back(static_cast<std::uint8_t>(v>>8));
        if (encoded[i+3]!='=') bytes.push_back(static_cast<std::uint8_t>(v));
    }
    return bytes;
}
static std::vector<std::uint8_t> exact_wav(const AsrWireRequest& req) {
    REQUIRE(req.path=="/v1beta/models/fixture-asr:generateContent");
    const auto root=nlohmann::json::parse(req.body);
    REQUIRE(root.size()==2);
    REQUIRE(root["contents"].size()==1&&root["contents"][0]["role"]=="user");
    const auto& parts=root["contents"][0]["parts"];
    REQUIRE(parts.size()==2 && parts[0].size()==1 && parts[0]["text"].is_string() && parts[0]["text"].get_ref<const std::string&>()==kTranscribePrompt);
    const auto& in=parts[1]["inlineData"];
    REQUIRE(parts[1].size()==1 && in.size()==2 && in["mimeType"]=="audio/wav");
    REQUIRE(root["generationConfig"]["candidateCount"]==1);
    return decode_b64(in["data"].get<std::string>());
}
static std::uint32_t le(const std::vector<std::uint8_t>& v,std::size_t at,unsigned n) {
    std::uint32_t x=0;for(unsigned i=0;i<n;++i)x|=std::uint32_t(v.at(at+i))<<(8*i);return x;
}
struct Exchange final : IOfflineAudioExchange {
    unsigned calls=0;
    std::size_t payload_bytes=0;
    bool bad=false;
    ph::HttpResponse exchange(const AsrWireRequest& req,const ph::CancelToken& token) override {
        REQUIRE(!token.is_cancelled());
        ++calls;
        const auto wav=exact_wav(req); payload_bytes=wav.size()-44;
        if (bad) { auto r=transcript_response();r.body=R"({"candidates":[{"finishReason":"SAFETY"}]})";return r; }
        return transcript_response();
    }
};
struct BlockingExchange final : IOfflineAudioExchange {
    std::mutex mu;
    std::condition_variable cv;
    bool entered=false, released=false;
    bool cancelled=false;
    const ph::CancelToken* active_token=nullptr;
    bool cancellation_requested(){std::lock_guard<std::mutex> lock(mu);return active_token&&active_token->is_cancelled();}
    ph::HttpResponse exchange(const AsrWireRequest&,const ph::CancelToken& token) override {
        std::unique_lock<std::mutex> lock(mu);
        active_token=&token;entered=true;cv.notify_all();
        cv.wait(lock,[&]{return released;});
        cancelled=token.is_cancelled();active_token=nullptr;
        return transcript_response(); // deliberately late, even on cancel
    }
    void await_entry(){std::unique_lock<std::mutex> lock(mu);cv.wait(lock,[&]{return entered;});}
    void release(){std::lock_guard<std::mutex> lock(mu);released=true;cv.notify_all();}
};
static void codec() {
    ph::CancelToken token;
    AsrWireRequest req;
    const std::vector<std::uint8_t> pcm={0,1,0xfe,0xff,3,4};
    REQUIRE(build_gemini_asr_request("models/fixture-asr",pcm,token,req)==AsrWireStatus::Ok);
    const auto wav=exact_wav(req);
    REQUIRE(wav.size()==44+pcm.size());
    REQUIRE(std::string(wav.begin(),wav.begin()+4)=="RIFF");
    REQUIRE(std::string(wav.begin()+8,wav.begin()+16)=="WAVEfmt ");
    REQUIRE(le(wav,4,4)==36+pcm.size() && le(wav,16,4)==16 && le(wav,20,2)==1);
    REQUIRE(le(wav,22,2)==1 && le(wav,24,4)==16000 && le(wav,28,4)==32000 &&
        le(wav,32,2)==2 && le(wav,34,2)==16 && le(wav,40,4)==pcm.size());
    REQUIRE(std::equal(pcm.begin(),pcm.end(),wav.begin()+44));
    REQUIRE(build_gemini_asr_request("fixture-asr",std::vector<std::uint8_t>(kMaxPcmBytes),token,req)==AsrWireStatus::Ok);
    REQUIRE(req.body.size()<kMaxBodyBytes && exact_wav(req).size()==kMaxPcmBytes+44);
    // Prove the body/path fit the existing strict HTTP contract without any
    // transport call. The only key is a synthetic validation placeholder.
    ph::HttpRequest http;
    http.host=ph::ProviderHost::Gemini;http.path=req.path;http.body=req.body;
    http.headers={{"Content-Type","application/json"}};
    http.ephemeral_api_key="synthetic-test-only";
    ph::HttpSecurityPolicy policy;
    REQUIRE(ph::validate_request(http,policy,nullptr,nullptr)==ph::HttpError::DisabledByDefault);
    policy.enabled=true;
    REQUIRE(ph::validate_request(http,policy,nullptr,nullptr)==ph::HttpError::None);
    ph::wipe_string(http.body);
    REQUIRE(build_gemini_asr_request("models/../bad",pcm,token,req)==AsrWireStatus::InvalidModel && req.body.empty());
    REQUIRE(build_gemini_asr_request("fixture-asr",{1},token,req)==AsrWireStatus::InvalidAudio && req.body.empty());
    REQUIRE(build_gemini_asr_request("fixture-asr",std::vector<std::uint8_t>(kMaxPcmBytes+2),token,req)==AsrWireStatus::InvalidAudio);
    std::string text;
    REQUIRE(parse_gemini_transcript(transcript_response().body,token,text)==AsrWireStatus::Ok && text=="合成语音测试");
    for (const auto* bad : {
        R"({"candidates":[{"content":{"parts":[{"text":"a","text":"b"}]},"finishReason":"STOP"}]})",
        R"({"candidates":[{"content":{"parts":[{"functionCall":{"name":"bad"}}]},"finishReason":"STOP"}]})",
        R"({"candidates":[{"content":{"parts":[{"text":"a","thought":true}]},"finishReason":"STOP"}]})",
        R"({"candidates":[{"content":{"parts":[{"text":"a"},{"text":"b"}]},"finishReason":"STOP"}]})",
        R"({"candidates":[{"content":{"parts":[{"text":"a"}]},"finishReason":"MAX_TOKENS"}]})",
        R"({"candidates":[{"content":{"parts":[{"text":"a\u202e"}]},"finishReason":"STOP"}]})",
        R"({"candidates":[{"content":{"parts":[{"text":" "}]},"finishReason":"STOP"}]})"
    }) {
        text="stale";
        REQUIRE(parse_gemini_transcript(bad,token,text)==AsrWireStatus::InvalidResponse && text.empty());
    }
    auto nul=transcript_response().body;nul.push_back('\0');nul+="{}";
    text="stale";
    REQUIRE(parse_gemini_transcript(nul,token,text)==AsrWireStatus::InvalidResponse&&text.empty());
    REQUIRE(parse_gemini_transcript(R"({"promptFeedback":{"blockReason":"SAFETY"}})",token,text)==AsrWireStatus::SafetyBlocked);
    token.cancel();
    REQUIRE(build_gemini_asr_request("fixture-asr",pcm,token,req)==AsrWireStatus::Cancelled && req.body.empty());
    REQUIRE(parse_gemini_transcript(transcript_response().body,token,text)==AsrWireStatus::Cancelled && text.empty());
}
static void batch() {
    Clock clock; vs::VoiceSessionModel model(clock);
    auto exchange=std::make_shared<Exchange>();
    AsrBatchSession disabled(model);
    auto confirm=prepare(model);
    vs::SessionHandle h;
    REQUIRE(disabled.start(confirm,"fixture-asr",h)==BatchStatus::Disabled);
    AsrBatchSession session(model,exchange);
    REQUIRE(session.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    const std::vector<std::uint8_t> pcm(3200,0x21);
    REQUIRE(session.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(session.append(h,2,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(exchange->calls==0);
    vs::VirtualCandidate candidate;
    REQUIRE(session.finish(h,1,candidate)==BatchStatus::Ok);
    REQUIRE(exchange->calls==1 && exchange->payload_bytes==6400 && session.can_display(candidate));
    REQUIRE(!candidate.direct_commit_allowed);
    vs::VirtualCandidate other;
    REQUIRE(session.finish(h,2,other)==BatchStatus::Busy && other.text.empty()&&exchange->calls==1);
    auto forged=candidate;forged.text="fake";
    std::string selected;
    REQUIRE(!session.select(forged,selected)&&selected.empty());
    REQUIRE(session.select(candidate,selected)&&selected=="合成语音测试");
    REQUIRE(!session.select(candidate,selected)&&selected.empty());
    REQUIRE(!session.can_display(candidate));

    confirm=prepare(model);
    REQUIRE(session.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    for (std::uint64_t i=1;i<=50;++i) REQUIRE(session.append(h,i,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(session.append(h,51,meta(pcm.size()),pcm)==BatchStatus::OverBudget);
    REQUIRE(session.finish(h,1,candidate)==BatchStatus::Stale && candidate.text.empty() && exchange->calls==1);
    confirm=prepare(model);
    REQUIRE(session.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    REQUIRE(session.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    exchange->bad=true;
    REQUIRE(session.finish(h,1,candidate)==BatchStatus::InvalidResult && candidate.text.empty());
    confirm=prepare(model);exchange->bad=false;
    REQUIRE(session.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    REQUIRE(session.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(session.finish(h,1,candidate)==BatchStatus::Ok);
    clock.now.store(candidate.expires_at_ms);
    REQUIRE(!session.can_display(candidate) && !session.select(candidate,selected) && selected.empty());
}
static void cancellation(bool explicit_cancel) {
    Clock clock;vs::VoiceSessionModel model(clock);
    auto exchange=std::make_shared<BlockingExchange>();
    AsrBatchSession session(model,exchange);
    auto confirm=prepare(model);
    vs::SessionHandle h;
    REQUIRE(session.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    std::vector<std::uint8_t> pcm(3200,0);
    REQUIRE(session.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    vs::VirtualCandidate result;
    BatchStatus status=BatchStatus::Ok;
    std::thread thread([&]{status=session.finish(h,1,result);});
    exchange->await_entry();
    if (explicit_cancel) session.cancel(); else model.on_focus_change("different");
    auto next=prepare(model);vs::SessionHandle h2;
    REQUIRE(session.start(next,"fixture-asr",h2)==BatchStatus::Busy);
    exchange->release();thread.join();
    REQUIRE(status==(explicit_cancel?BatchStatus::Cancelled:BatchStatus::Stale) && result.text.empty());
    REQUIRE(exchange->cancelled==explicit_cancel);
    REQUIRE(session.start(next,"fixture-asr",h2)==BatchStatus::Ok);
    session.cancel();
}
template<class Predicate> static void wait_bounded(Predicate ready){
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!ready()){
        REQUIRE(std::chrono::steady_clock::now()<until);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
static void async_owner(){
    Clock clock;vs::VoiceSessionModel model(clock);
    AsyncAsrOwner disabled(model);
    auto confirm=prepare(model);vs::SessionHandle h;
    REQUIRE(disabled.start(confirm,"fixture-asr",h)==BatchStatus::Disabled);
    auto exchange=std::make_shared<Exchange>();AsyncAsrOwner owner(model,exchange);
    REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    const std::vector<std::uint8_t> pcm(3200,0x4e);
    REQUIRE(owner.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(owner.request_finish(h,1)==BatchStatus::Ok);
    REQUIRE(owner.request_finish(h,2)==BatchStatus::Busy);
    REQUIRE(owner.append(h,2,meta(pcm.size()),pcm)==BatchStatus::Busy);
    std::optional<AsrCompletion> completion;
    wait_bounded([&]{completion=owner.poll(h);return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::Ok&&exchange->calls==1);
    REQUIRE(!owner.poll(h)&&owner.can_display(h,completion->candidate));
    std::string text;auto forged=completion->candidate;forged.text="forged";
    REQUIRE(!owner.can_display(h,forged));
    REQUIRE(!owner.select(h,forged,text)&&text.empty());
    REQUIRE(owner.can_display(h,completion->candidate));
    REQUIRE(owner.select(h,completion->candidate,text)&&text=="合成语音测试");
    REQUIRE(!owner.select(h,completion->candidate,text)&&text.empty());
    auto old=h;confirm=prepare(model);
    REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    REQUIRE(!owner.cancel(old)&&owner.request_finish(old,1)==BatchStatus::Stale);
    REQUIRE(owner.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    exchange->bad=true;REQUIRE(owner.request_finish(h,1)==BatchStatus::Ok);
    wait_bounded([&]{completion=owner.poll(h);return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::InvalidResult&&completion->candidate.text.empty());
    REQUIRE(!owner.poll(h));
    confirm=prepare(model);exchange->bad=false;
    REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    REQUIRE(owner.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(owner.request_finish(h,1)==BatchStatus::Ok);
    wait_bounded([&]{return !owner.draining()&&(completion=owner.poll(h)).has_value();});
    REQUIRE(completion->status==BatchStatus::Ok);
    clock.now=completion->candidate.expires_at_ms;
    REQUIRE(!owner.can_display(h,completion->candidate));
    REQUIRE(!owner.select(h,completion->candidate,text)&&text.empty());
    REQUIRE(!owner.cancel(h)); // expired delivered owner state is reclaimed
    confirm=prepare(model);REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    REQUIRE(owner.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(owner.request_finish(h,1)==BatchStatus::Ok);
    wait_bounded([&]{completion=owner.poll(h);return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::Ok);
    auto expired=h;clock.now=completion->candidate.expires_at_ms;
    // Start can directly reclaim a stale delivered lease without an extra cancel.
    confirm=prepare(model);REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    REQUIRE(!owner.cancel(expired));REQUIRE(owner.cancel(h));owner.request_shutdown();
    REQUIRE(owner.start(prepare(model),"fixture-asr",h)==BatchStatus::Disabled);
}
static void async_cancel(bool shutdown){
    Clock clock;vs::VoiceSessionModel model(clock);
    auto exchange=std::make_shared<BlockingExchange>();
    AsyncAsrOwner owner(model,exchange);auto confirm=prepare(model);vs::SessionHandle h,h2;
    REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    std::vector<std::uint8_t> pcm(3200,0);
    REQUIRE(owner.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(owner.request_finish(h,1)==BatchStatus::Ok);
    exchange->await_entry(); // proves the exchange is actually blocked in the owner thread
    REQUIRE(owner.draining()&&!owner.poll(h));
    if(shutdown)owner.request_shutdown();else REQUIRE(owner.cancel(h));
    // Cancel returns while the deliberately uncooperative exchange is blocked.
    REQUIRE(owner.draining()&&!owner.poll(h));
    auto next=prepare(model);
    REQUIRE(owner.start(next,"fixture-asr",h2)==(shutdown?BatchStatus::Disabled:BatchStatus::Busy));
    exchange->release();wait_bounded([&]{return !owner.draining();});
    REQUIRE(exchange->cancelled&&!owner.poll(h));
    if(!shutdown){
        REQUIRE(owner.start(next,"fixture-asr",h2)==BatchStatus::Ok);
        REQUIRE(!owner.cancel(h));
        REQUIRE(owner.cancel(h2));
    }
}
static void async_focus_loss(){
    Clock clock;vs::VoiceSessionModel model(clock);
    auto exchange=std::make_shared<BlockingExchange>();AsyncAsrOwner owner(model,exchange);
    auto confirm=prepare(model);vs::SessionHandle h;
    REQUIRE(owner.start(confirm,"fixture-asr",h)==BatchStatus::Ok);
    std::vector<std::uint8_t> pcm(3200,0);
    REQUIRE(owner.append(h,1,meta(pcm.size()),pcm)==BatchStatus::Ok);
    REQUIRE(owner.request_finish(h,1)==BatchStatus::Ok);
    exchange->await_entry();model.on_focus_change("new_focus");exchange->release();
    std::optional<AsrCompletion> completion;
    wait_bounded([&]{completion=owner.poll(h);return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::Stale&&completion->candidate.text.empty());
    REQUIRE(!owner.poll(h));REQUIRE(!owner.cancel(h));
}

struct CaptureFixture final:vc::ICaptureDevice{
    std::vector<std::vector<std::uint8_t>> frames;
    std::function<void()> on_read;
    unsigned opens=0,reads=0;
    std::atomic<unsigned> closes{0};
    bool open_ok=true,timeout_first=false,read_fault=false;
    bool open()override{++opens;return open_ok;}
    vc::ReadStatus read(vc::PcmFrame& frame,std::uint32_t wait_ms)override{
        REQUIRE(wait_ms==vc::kReadWaitMs);
        const unsigned i=reads++;
        if(on_read)on_read();
        if(read_fault)return vc::ReadStatus::Fault;
        if(timeout_first&&i==0)return vc::ReadStatus::Timeout;
        const auto index=i-(timeout_first?1u:0u);
        if(index>=frames.size())return vc::ReadStatus::Timeout;
        const auto& bytes=frames[index];
        REQUIRE(bytes.size()<=vc::kFrameCapacity);
        std::copy(bytes.begin(),bytes.end(),frame.writable_data());
        REQUIRE(frame.set_size(bytes.size()));
        return vc::ReadStatus::Frame;
    }
    void interrupt()noexcept override{}
    void close()noexcept override{++closes;}
};
struct CaptureCheckingExchange final:IOfflineAudioExchange{
    CaptureFixture& capture;
    std::vector<std::uint8_t> expected;
    std::atomic<unsigned> calls{0};
    CaptureCheckingExchange(CaptureFixture& c,std::vector<std::uint8_t> bytes)
        :capture(c),expected(std::move(bytes)){}
    ph::HttpResponse exchange(const AsrWireRequest& req,const ph::CancelToken& token)override{
        REQUIRE(!token.is_cancelled()&&capture.closes==1);
        const auto wav=exact_wav(req);
        REQUIRE(wav.size()==expected.size()+44&&le(wav,40,4)==expected.size());
        REQUIRE(std::equal(expected.begin(),expected.end(),wav.begin()+44));
        ++calls;return transcript_response();
    }
};
static void capture_driver_success(bool exhaust){
    Clock clock;vs::VoiceSessionModel model(clock);
    CaptureFixture device;vc::CaptureArbiter arbiter;
    if(exhaust)device.frames.assign(50,std::vector<std::uint8_t>(3200,0x72));
    else device.frames={{1,2,3,4},{5,6,7,8,9,10}};
    device.timeout_first=true;
    std::vector<std::uint8_t> expected;
    for(const auto& bytes:device.frames)expected.insert(expected.end(),bytes.begin(),bytes.end());
    auto exchange=std::make_shared<CaptureCheckingExchange>(device,expected);
    OfflineAsrCaptureDriver driver(model,device,arbiter,exchange,true);
    auto confirmation=prepare(model);
    REQUIRE(driver.start(confirmation,"fixture-asr",true)==vc::CaptureStatus::Ready);
    REQUIRE(device.opens==1&&driver.pump()==vc::CaptureStatus::Timeout);
    for(std::size_t i=0;i<device.frames.size();++i)REQUIRE(driver.pump()==vc::CaptureStatus::Frame);
    REQUIRE(exchange->calls==0&&!driver.poll());
    if(exhaust){
        REQUIRE(driver.pump()==vc::CaptureStatus::Exhausted&&device.closes==1);
        REQUIRE(driver.pump()==vc::CaptureStatus::Exhausted&&exchange->calls==0);
    }
    REQUIRE(driver.finish()==BatchStatus::Ok&&device.closes==1);
    REQUIRE(driver.finish()==BatchStatus::Stale);
    std::optional<AsrCompletion> completion;
    wait_bounded([&]{completion=driver.poll();return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::Ok&&exchange->calls==1);
    REQUIRE(completion->candidate.text=="合成语音测试"&&!completion->candidate.direct_commit_allowed);
    REQUIRE(driver.can_display(completion->candidate)&&!driver.poll());
    std::string text="old";
    auto forged=completion->candidate;forged.text+="x";
    REQUIRE(!driver.select(forged,text)&&text.empty());
    REQUIRE(driver.select(completion->candidate,text)&&text=="合成语音测试");
    REQUIRE(!driver.select(completion->candidate,text)&&text.empty());
    driver.cancel();REQUIRE(device.closes==1);
}
static void capture_driver_failures(){
    for(unsigned mode=0;mode<7;++mode){
        Clock clock;vs::VoiceSessionModel model(clock);
        CaptureFixture device;vc::CaptureArbiter arbiter;
        device.frames={{1,2,3,4}};
        auto exchange=std::make_shared<Exchange>();
        auto confirmation=prepare(model);
        device.open_ok=mode!=2;
        device.read_fault=mode==3;
        if(mode==4)device.on_read=[&]{model.on_focus_change("other_focus");};
        OfflineAsrCaptureDriver driver(model,device,arbiter,exchange,mode!=0);
        const auto started=driver.start(confirmation,"fixture-asr",mode!=1);
        if(mode<2){
            REQUIRE(started==vc::CaptureStatus::Denied&&device.opens==0&&device.closes==0);
        }else if(mode==2){
            REQUIRE(started==vc::CaptureStatus::Fault&&device.closes==1);
        }else{
            REQUIRE(started==vc::CaptureStatus::Ready);
            if(mode==3)REQUIRE(driver.pump()==vc::CaptureStatus::Fault);
            if(mode==4)REQUIRE(driver.pump()==vc::CaptureStatus::Cancelled);
            if(mode==5)REQUIRE(driver.finish()==BatchStatus::Empty);
            if(mode==6){
                REQUIRE(driver.pump()==vc::CaptureStatus::Frame);
                driver.cancel();
            }
            REQUIRE(device.closes==1);
        }
        REQUIRE(driver.finish()==BatchStatus::Stale&&!driver.poll()&&exchange->calls==0);
        REQUIRE(driver.start(confirmation,"fixture-asr",true)==vc::CaptureStatus::Denied);
        driver.cancel();
        REQUIRE(device.closes==(mode<2?0u:1u));
    }
}
static void capture_driver_cancel_exchange(){
    Clock clock;vs::VoiceSessionModel model(clock);
    CaptureFixture device;vc::CaptureArbiter arbiter;
    device.frames={{1,2,3,4}};
    auto exchange=std::make_shared<BlockingExchange>();
    {
        OfflineAsrCaptureDriver driver(model,device,arbiter,exchange,true);
        REQUIRE(driver.start(prepare(model),"fixture-asr",true)==vc::CaptureStatus::Ready);
        REQUIRE(driver.pump()==vc::CaptureStatus::Frame);
        REQUIRE(driver.finish()==BatchStatus::Ok);
        {
            std::unique_lock<std::mutex> lock(exchange->mu);
            REQUIRE(exchange->cv.wait_for(lock,std::chrono::seconds(3),[&]{return exchange->entered;}));
        }
        REQUIRE(device.closes==1&&!driver.poll());
        driver.cancel();REQUIRE(!driver.poll());
        exchange->release();
    }
    REQUIRE(exchange->cancelled&&device.closes==1);
}

static void shared_asr_live_arbiter(){
    namespace lr=hagemi::live_runtime;
    Clock clock;vs::VoiceSessionModel asr(clock),live(clock);
    CaptureFixture asr_device,live_device;vc::CaptureArbiter arbiter;
    asr_device.frames={{1,2,3,4}};live_device.frames={{5,6,7,8}};
    auto exchange=std::make_shared<BlockingExchange>();
    OfflineAsrCaptureDriver driver(asr,asr_device,arbiter,exchange,true);
    REQUIRE(driver.start(prepare(asr),"fixture-asr",true)==vc::CaptureStatus::Ready);
    auto begin_live=[&](lr::OfflineLiveSession& s,vs::SessionHandle& h,std::string& wire){
        vs::SessionConfig cfg;cfg.kind=vs::SessionKind::Live;cfg.locale="zh-CN";
        cfg.max_duration_ms=20000;cfg.max_frames=128;
        vs::HostContext ctx;ctx.session_id="fixture-live";ctx.focus_id="fixture_live_focus";
        ctx.permission_epoch=1;ctx.revision=1;ctx.live_permission_granted=true;
        REQUIRE(live.configure(cfg)==vs::VoiceStatus::Ok);
        live.set_enabled(vs::SessionKind::Live,true);
        REQUIRE(live.update_host_context(ctx)==vs::VoiceStatus::Ok);
        vs::SessionConfirmation c;REQUIRE(live.request_confirmation(vs::SessionKind::Live,c)==vs::VoiceStatus::Ok);
        REQUIRE(s.start(c,"fixture-live",h,wire)==lr::LiveStatus::Ok);
        REQUIRE(s.server_message(h,0,R"({"setupComplete":{}})")==lr::LiveStatus::Ok);
    };
    lr::OfflineLiveSession s(live,true);vs::SessionHandle h;std::string wire;
    begin_live(s,h,wire);
    {
        lr::OfflineLiveCaptureDriver blocked(s,live,h,live_device,arbiter,true);
        REQUIRE(blocked.start(wire,true)==vc::CaptureStatus::Denied&&wire.empty());
        REQUIRE(live_device.opens==0&&asr_device.closes==0);
    }
    REQUIRE(s.transport_closed(h)==lr::LiveStatus::Closed);
    REQUIRE(driver.pump()==vc::CaptureStatus::Frame);
    REQUIRE(driver.finish()==BatchStatus::Ok);
    {
        std::unique_lock<std::mutex> lock(exchange->mu);
        REQUIRE(exchange->cv.wait_for(lock,std::chrono::seconds(3),[&]{return exchange->entered;}));
    }
    REQUIRE(asr_device.closes==1);
    begin_live(s,h,wire); // independently confirmed again
    {
        lr::OfflineLiveCaptureDriver allowed(s,live,h,live_device,arbiter,true);
        REQUIRE(allowed.start(wire,true)==vc::CaptureStatus::Ready&&live_device.opens==1);
        REQUIRE(allowed.pump(wire)==vc::CaptureStatus::Frame);
        REQUIRE(nlohmann::json::parse(wire)["realtimeInput"]["audio"]["data"]=="BQYHCA==");
        REQUIRE(allowed.finish(wire)==lr::LiveStatus::Ok&&live_device.closes==1);
    }
    REQUIRE(!driver.poll()&&s.phase()==lr::LivePhase::Receiving);
    driver.cancel();exchange->release();
}
static void settings_revoke_blocked_exchange(){
    Clock clock;vs::VoiceSessionModel model(clock,vs::VoiceAuthorityMode::SettingsBoundOfflineFixture);
    vc::CaptureArbiter arbiter;CaptureFixture device;device.frames={{1,2,3,4}};
    auto exchange=std::make_shared<BlockingExchange>();
    vs::VoiceSettingsPublication p;p.source_instance=9;p.generation=1;p.expires_at_ms=6000;p.load_ok=true;
    p.settings.ai_features_enabled=true;p.settings.cloud_calls_enabled=true;p.settings.voice_input_enabled=true;
    p.settings.provider=hagemi::app_settings::ProviderChoice::GeminiApi;p.settings.model_id="models/fixture-asr";
    REQUIRE(model.publish_settings(p)==vs::VoiceStatus::Ok);
    const auto confirm=prepare(model);
    {
        OfflineAsrCaptureDriver wrong(model,device,arbiter,exchange,true);
        REQUIRE(wrong.start(confirm,"fixture-other",true)==vc::CaptureStatus::Denied&&device.opens==0);
    }
    OfflineAsrCaptureDriver driver(model,device,arbiter,exchange,true);
    REQUIRE(driver.start(confirm,"fixture-asr",true)==vc::CaptureStatus::Ready);
    REQUIRE(driver.pump()==vc::CaptureStatus::Frame&&driver.finish()==BatchStatus::Ok);
    exchange->await_entry();
    p.generation=2;p.settings.voice_input_enabled=false;
    REQUIRE(model.publish_settings(p)==vs::VoiceStatus::Ok&&!model.indicators().mic_indicator_visible);
    exchange->release();
    std::optional<AsrCompletion> completion;
    wait_bounded([&]{completion=driver.poll();return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::Stale&&completion->candidate.text.empty());
    REQUIRE(device.closes==1&&!driver.poll());
}
namespace lr=hagemi::live_runtime;
struct HostSettingsDirectory {
    std::filesystem::path root;
    HostSettingsDirectory(){
        const auto temp=std::filesystem::temp_directory_path();
        for(unsigned n=0;n<64;++n){
            auto path=temp/("hagemi-offline-voice-host-"+std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count())+"-"+std::to_string(n));
            if(std::filesystem::create_directory(path)){root=std::move(path);return;}
        }
        std::abort();
    }
    ~HostSettingsDirectory(){std::error_code ec;if(!root.empty())std::filesystem::remove_all(root,ec);}
};
struct HostTransportState {
    std::deque<std::pair<std::uint64_t,std::string>> incoming;
    std::vector<std::string> sent;
    unsigned closes=0;
};
struct HostTransport final:lr::IOfflineLiveTransport{
    HostTransportState& state;
    explicit HostTransport(HostTransportState& s):state(s){}
    bool send_text(std::string_view text,std::uint64_t)override{
        state.sent.emplace_back(text);return true;
    }
    lr::OfflineReceiveProgress poll(lr::OfflineReceiveFrame& frame)override{
        if(state.incoming.empty())return lr::OfflineReceiveProgress::Idle;
        auto item=std::move(state.incoming.front());state.incoming.pop_front();
        REQUIRE(item.second.size()<=frame.bytes.size());
        frame.observed_generation=item.first;frame.kind=lr::ReceiveKind::TextFinal;
        frame.size=item.second.size();std::copy(item.second.begin(),item.second.end(),frame.bytes.begin());
        return lr::OfflineReceiveProgress::Frame;
    }
    void close()noexcept override{++state.closes;state.incoming.clear();}
};
struct HostPlaybackState {std::vector<std::uint8_t> pending;unsigned begins=0,aborts=0;};
struct HostPlayback final:lr::IOfflinePlaybackSink{
    HostPlaybackState& state;
    explicit HostPlayback(HostPlaybackState& s):state(s){}
    bool begin_pcm24k(const std::vector<std::uint8_t>& pcm)override{
        ++state.begins;state.pending=pcm;return true;
    }
    lr::SinkProgress poll()override{return lr::SinkProgress::Pending;}
    void abort()noexcept override{++state.aborts;state.pending.clear();}
};
static void integrated_settings_voice_host(){
    HostSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();
    cfg.ai_features_enabled=true;cfg.cloud_calls_enabled=true;cfg.voice_input_enabled=true;cfg.live_companion_enabled=true;
    cfg.provider=hagemi::app_settings::ProviderChoice::GeminiApi;cfg.model_id="models/fixture-asr";
    REQUIRE(store.save(cfg).ok());
    Clock clock;CaptureFixture device;device.frames.assign(8,{1,2,3,4});
    HostTransportState transport1,transport2,transport3;HostPlaybackState sink1,sink2,sink3;
    auto blocked=std::make_shared<BlockingExchange>();
    auto fresh=std::make_shared<Exchange>();
    OfflineVoiceHost off(clock,store,device);
    vs::SessionConfirmation denied;
    REQUIRE(off.reload(5000)==vs::VoiceStatus::FeatureDisabled);
    REQUIRE(off.request_confirmation(vs::SessionKind::Asr,denied)==vs::VoiceStatus::FeatureDisabled);
    OfflineVoiceHost host(clock,store,device,true);
    vs::HostContext ctx;ctx.session_id="fixture";ctx.focus_id="fixture_focus";ctx.permission_epoch=1;ctx.revision=1;
    ctx.asr_permission_granted=true;ctx.live_permission_granted=true;
    vs::SessionConfig asr_cfg;asr_cfg.kind=vs::SessionKind::Asr;asr_cfg.locale="zh-CN";asr_cfg.max_frames=128;
    asr_cfg.max_duration_ms=10000;
    auto live_cfg=asr_cfg;live_cfg.kind=vs::SessionKind::Live;live_cfg.max_duration_ms=20000;
    REQUIRE(host.configure(asr_cfg)==vs::VoiceStatus::Ok&&host.configure(live_cfg)==vs::VoiceStatus::Ok);
    REQUIRE(host.update_host_context(ctx)==vs::VoiceStatus::Ok);
    REQUIRE(!host.is_enabled(vs::SessionKind::Asr));
    REQUIRE(host.request_confirmation(vs::SessionKind::Asr,denied)==vs::VoiceStatus::FeatureDisabled);
    REQUIRE(host.reload(5000)==vs::VoiceStatus::Ok);
    auto confirm=[&](vs::SessionKind kind){
        vs::SessionConfirmation c;REQUIRE(host.request_confirmation(kind,c)==vs::VoiceStatus::Ok);return c;
    };
    auto first=confirm(vs::SessionKind::Asr);
    REQUIRE(host.start_asr(first,"wrong",blocked,true)==vc::CaptureStatus::Denied&&device.opens==0);
    REQUIRE(host.start_asr(first,"fixture-asr",blocked,true)==vc::CaptureStatus::Ready);
    auto live_first=confirm(vs::SessionKind::Live);
    REQUIRE(host.start_live(live_first,"fixture-asr",std::make_unique<HostTransport>(transport1),
                            std::make_unique<HostPlayback>(sink1),true)==lr::LiveStatus::Ok);
    transport1.incoming.push_back({0,R"({"setupComplete":{}})"});
    REQUIRE(host.receive_live_once()==lr::LiveStatus::Ok);
    REQUIRE(host.begin_live_capture()==vc::CaptureStatus::Denied&&device.opens==1);
    host.close_live();
    REQUIRE(transport1.closes==1&&device.closes==0);
    REQUIRE(host.capture_asr_once()==vc::CaptureStatus::Frame&&host.finish_asr()==BatchStatus::Ok);
    {
        std::unique_lock<std::mutex> lock(blocked->mu);
        REQUIRE(blocked->cv.wait_for(lock,std::chrono::seconds(3),[&]{return blocked->entered;}));
    }
    REQUIRE(device.closes==1);
    REQUIRE(host.reload(5000)==vs::VoiceStatus::Ok); // same actual config, new generation
    REQUIRE(blocked->cancellation_requested()&&!host.poll_asr());
    auto while_draining=confirm(vs::SessionKind::Asr);
    REQUIRE(host.start_asr(while_draining,"fixture-asr",fresh,true)==vc::CaptureStatus::Denied&&fresh->calls==0);
    // Live may use capture whilst the old ASR exchange cooperatively drains.
    REQUIRE(host.start_live(confirm(vs::SessionKind::Live),"fixture-asr",std::make_unique<HostTransport>(transport2),
                            std::make_unique<HostPlayback>(sink2),true)==lr::LiveStatus::Ok);
    transport2.incoming.push_back({0,R"({"setupComplete":{}})"});
    REQUIRE(host.receive_live_once()==lr::LiveStatus::Ok&&host.begin_live_capture()==vc::CaptureStatus::Ready);
    REQUIRE(host.capture_live_once()==vc::CaptureStatus::Frame&&host.finish_live_capture()==lr::LiveStatus::Ok);
    transport2.incoming.push_back({1,R"({"serverContent":{"modelTurn":{"role":"model","parts":[{"inlineData":{"mimeType":"audio/pcm;rate=24000","data":"AQIDBA=="}}]}}})"});
    REQUIRE(host.receive_live_once()==lr::LiveStatus::Ok);
    (void)confirm(vs::SessionKind::Asr); // authorization sweep must not play audio
    REQUIRE(sink2.begins==0 && sink2.pending.empty());
    REQUIRE(host.tick_live()==lr::PlaybackProgress::InFlight&&sink2.pending==std::vector<std::uint8_t>({1,2,3,4}));
    cfg.live_companion_enabled=false;REQUIRE(store.save(cfg).ok());
    REQUIRE(host.reload(5000)==vs::VoiceStatus::Ok);
    REQUIRE(!host.is_enabled(vs::SessionKind::Live)&&host.is_enabled(vs::SessionKind::Asr));
    REQUIRE(sink2.pending.empty()&&sink2.aborts==1&&transport2.closes==1&&device.closes==2);
    REQUIRE(host.request_confirmation(vs::SessionKind::Live,denied)==vs::VoiceStatus::FeatureDisabled);
    blocked->release();
    wait_bounded([&]{return host.retire_asr();});
    REQUIRE(blocked->cancelled&&!host.poll_asr());
    REQUIRE(host.start_asr(while_draining,"fixture-asr",fresh,true)==vc::CaptureStatus::Denied);
    REQUIRE(host.start_asr(confirm(vs::SessionKind::Asr),"fixture-asr",fresh,true)==vc::CaptureStatus::Ready);
    REQUIRE(host.capture_asr_once()==vc::CaptureStatus::Frame&&host.finish_asr()==BatchStatus::Ok);
    std::optional<AsrCompletion> completion;
    wait_bounded([&]{completion=host.poll_asr();return completion.has_value();});
    REQUIRE(completion->status==BatchStatus::Ok&&fresh->calls==1&&host.can_display_asr(completion->candidate));
    std::string text;
    REQUIRE(host.select_asr(completion->candidate,text)&&text=="合成语音测试");
    REQUIRE(!host.select_asr(completion->candidate,text)&&text.empty());
    REQUIRE(host.start_asr(confirm(vs::SessionKind::Asr),"fixture-asr",fresh,true)==vc::CaptureStatus::Ready);
    clock.now=6000;host.sweep();
    REQUIRE(device.opens==4&&device.closes==4&&host.capture_asr_once()==vc::CaptureStatus::Denied);
    REQUIRE(!host.is_enabled(vs::SessionKind::Asr)&&fresh->calls==1);
    REQUIRE(store.load().ok()&&store.load().settings==cfg);
    clock.now=6001;
    REQUIRE(host.reload(5000)==vs::VoiceStatus::Ok);
    REQUIRE(host.start_asr(confirm(vs::SessionKind::Asr),"fixture-asr",fresh,true)==vc::CaptureStatus::Ready);
    {std::ofstream corrupt(dir.root/"settings.cfg",std::ios::binary|std::ios::trunc);corrupt<<"invalid";}
    REQUIRE(host.reload(5000)==vs::VoiceStatus::InvalidInput);
    REQUIRE(!host.is_enabled(vs::SessionKind::Asr)&&!host.is_enabled(vs::SessionKind::Live));
    REQUIRE(device.opens==5&&device.closes==5&&fresh->calls==1);
    // Corruption during actual Live capture must release the shared device
    // before the next admitted ASR, without requiring a Live poll/tick.
    cfg.live_companion_enabled=true;REQUIRE(store.save(cfg).ok());
    REQUIRE(host.reload(5000)==vs::VoiceStatus::Ok);
    REQUIRE(host.start_live(confirm(vs::SessionKind::Live),"fixture-asr",std::make_unique<HostTransport>(transport3),
                            std::make_unique<HostPlayback>(sink3),true)==lr::LiveStatus::Ok);
    transport3.incoming.push_back({0,R"({"setupComplete":{}})"});
    REQUIRE(host.receive_live_once()==lr::LiveStatus::Ok&&host.begin_live_capture()==vc::CaptureStatus::Ready);
    REQUIRE(device.opens==6&&device.closes==5);
    {std::ofstream corrupt(dir.root/"settings.cfg",std::ios::binary|std::ios::trunc);corrupt<<"invalid";}
    REQUIRE(host.reload(5000)==vs::VoiceStatus::InvalidInput);
    REQUIRE(device.closes==6&&transport3.closes==1&&host.capture_live_once()==vc::CaptureStatus::Denied);
    REQUIRE(store.save(cfg).ok()&&host.reload(5000)==vs::VoiceStatus::Ok);

    // Reclaimed arbiter and a separate physical ASR exchange. Expiry alone
    // (no disk reload or provider callback) signals cooperative cancellation.
    auto expires=std::make_shared<BlockingExchange>();
    REQUIRE(host.start_asr(confirm(vs::SessionKind::Asr),"fixture-asr",expires,true)==vc::CaptureStatus::Ready);
    REQUIRE(host.capture_asr_once()==vc::CaptureStatus::Frame&&host.finish_asr()==BatchStatus::Ok);
    {
        std::unique_lock<std::mutex> lock(expires->mu);
        REQUIRE(expires->cv.wait_for(lock,std::chrono::seconds(3),[&]{return expires->entered;}));
    }
    REQUIRE(device.opens==7&&device.closes==7&&!expires->cancellation_requested());
    clock.now=11001;host.sweep();
    REQUIRE(expires->cancellation_requested()&&!host.poll_asr()&&!host.is_enabled(vs::SessionKind::Asr));
    REQUIRE(host.reload(5000)==vs::VoiceStatus::Ok);
    REQUIRE(host.start_asr(confirm(vs::SessionKind::Asr),"fixture-asr",fresh,true)==vc::CaptureStatus::Denied);
    REQUIRE(fresh->calls==1);
    expires->release();wait_bounded([&]{return host.retire_asr();});
    REQUIRE(expires->cancelled&&!host.poll_asr());
    REQUIRE(host.start_asr(confirm(vs::SessionKind::Asr),"fixture-asr",fresh,true)==vc::CaptureStatus::Ready);
    REQUIRE(host.retire_asr()&&device.opens==8&&device.closes==8&&fresh->calls==1);

}
// Actual file mutation between the source read and the consumers: this
// must not split the Agent and voice generation. The next reload sees OFF.
static void shared_agent_voice_generation(){
    namespace ar=hagemi::agent_runtime;
    using Owner=hagemi::ai_backend::OfflineAgentVoiceOwner;
    HostSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();
    cfg.ai_features_enabled=true;cfg.cloud_calls_enabled=true;cfg.voice_input_enabled=true;cfg.live_companion_enabled=true;
    cfg.provider=hagemi::app_settings::ProviderChoice::GeminiApi;cfg.model_id="fixture-asr";
    REQUIRE(store.save(cfg).ok());
    struct SharedFixtureClock final:ar::ac::IClock{
        std::atomic<std::uint64_t> now{1000};
        mutable std::atomic<unsigned> samples{0};
        std::function<void()> after_read;
        std::uint64_t now_ms()const noexcept override{
            if(++samples==2&&after_read)after_read();
            return now.load();
        }
    } clock;
    CaptureFixture device;device.frames.assign(3,{1,2,3,4});
    std::mutex mu;std::condition_variable cv;bool release=false;
    const std::atomic_bool* token=nullptr;std::atomic<unsigned> calls{0};
    auto planner=[&](const std::string&,const std::atomic_bool& cancel){
        if(++calls==1){
            std::unique_lock<std::mutex> lock(mu);token=&cancel;cv.notify_all();
            REQUIRE(cv.wait_for(lock,std::chrono::seconds(4),[&]{return release;}));
            REQUIRE(cancel.load());token=nullptr;
        }
        return std::string(R"({"tool":"calculate","op":"add","a":20,"b":22})");
    };
    Owner off(clock,store,device,planner);
    REQUIRE(off.reload(5000).generation==0&&!off.agent_enabled()&&!off.voice_enabled(vs::SessionKind::Asr));
    Owner host(clock,store,device,planner,true);
    REQUIRE(!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Live));
    auto disabled=hagemi::app_settings::AppSettings::safe_defaults();
    clock.samples=0;
    clock.after_read=[&]{REQUIRE(store.save(disabled).ok());};
    auto first=host.reload(5000);
    REQUIRE(first.generation==1&&first.agent==ar::AgentSettingsStatus::Applied&&first.voice==vs::VoiceStatus::Ok);
    REQUIRE(store.load().ok()&&!store.load().settings.ai_features_enabled);
    REQUIRE(host.agent_enabled()&&host.voice_enabled(vs::SessionKind::Asr)&&host.voice_enabled(vs::SessionKind::Live));
    auto second=host.reload(5000);
    REQUIRE(second.generation==2&&second.agent==ar::AgentSettingsStatus::Disabled&&second.voice==vs::VoiceStatus::FeatureDisabled);
    REQUIRE(!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Asr)&&!host.voice_enabled(vs::SessionKind::Live));

    REQUIRE(store.save(cfg).ok()&&host.reload(5000).generation==3);
    ar::ac::ExecutionContext context;context.session_id="fixture";context.focus_id="fixture_focus";
    context.revision=1;context.permission_epoch=1;context.scope=ar::kInsertionScope;
    std::uint64_t seq=0;
    auto sample=[&]{return ar::AgentHostObservation{++seq,clock.now.load(),context,ar::AgentFocusClass::OrdinaryUnlocked,true};};
    auto ticket=host.submit_agent(sample(),"calculate","synthetic");REQUIRE(ticket);
    {std::unique_lock<std::mutex> lock(mu);REQUIRE(cv.wait_for(lock,std::chrono::seconds(3),[&]{return token!=nullptr;}));}
    vs::SessionConfig asr_cfg;asr_cfg.kind=vs::SessionKind::Asr;asr_cfg.locale="zh-CN";
    asr_cfg.max_frames=128;asr_cfg.max_duration_ms=10000;
    vs::HostContext ctx;ctx.session_id="fixture";ctx.focus_id="fixture_focus";ctx.permission_epoch=1;ctx.revision=1;
    ctx.asr_permission_granted=true;ctx.live_permission_granted=true;
    REQUIRE(host.configure_voice(asr_cfg)==vs::VoiceStatus::Ok&&host.update_voice_context(ctx)==vs::VoiceStatus::Ok);
    vs::SessionConfirmation confirm;
    REQUIRE(host.confirm_voice(vs::SessionKind::Asr,confirm)==vs::VoiceStatus::Ok);
    auto blocked=std::make_shared<BlockingExchange>();
    REQUIRE(host.start_asr(confirm,"fixture-asr",blocked,true)==vc::CaptureStatus::Ready);
    REQUIRE(host.capture_asr_once()==vc::CaptureStatus::Frame&&host.finish_asr()==BatchStatus::Ok);
    {std::unique_lock<std::mutex> lock(blocked->mu);
        REQUIRE(blocked->cv.wait_for(lock,std::chrono::seconds(3),[&]{return blocked->entered;}));}
    // Same-content reload cancels both physical callbacks before publication.
    REQUIRE(host.reload(5000).generation==4);
    {std::lock_guard<std::mutex> lock(mu);REQUIRE(token&&token->load());release=true;}cv.notify_all();
    REQUIRE(blocked->cancellation_requested()&&!host.poll_asr());blocked->release();
    wait_bounded([&]{return host.planner_idle()&&host.retire_asr();});
    REQUIRE(blocked->cancelled&&!host.poll_agent(ticket,sample()).preview);
    REQUIRE(host.start_asr(confirm,"fixture-asr",blocked,true)==vc::CaptureStatus::Denied);
    REQUIRE(host.agent_enabled()&&host.voice_enabled(vs::SessionKind::Asr));
    auto live_cfg=asr_cfg;live_cfg.kind=vs::SessionKind::Live;
    REQUIRE(host.configure_voice(live_cfg)==vs::VoiceStatus::Ok);
    vs::SessionConfirmation live_confirm;
    REQUIRE(host.confirm_voice(vs::SessionKind::Live,live_confirm)==vs::VoiceStatus::Ok);
    HostTransportState transport;HostPlaybackState sink;
    REQUIRE(host.start_live(live_confirm,"fixture-asr",std::make_unique<HostTransport>(transport),
                            std::make_unique<HostPlayback>(sink),true)==lr::LiveStatus::Ok);
    transport.incoming.push_back({0,R"({"setupComplete":{}})"});
    REQUIRE(host.receive_live_once()==lr::LiveStatus::Ok&&host.begin_live_capture()==vc::CaptureStatus::Ready);
    // One explicit aggregate revocation releases the Live transport and
    // capture, invalidates the old confirmation and denies Agent as well.
    host.revoke();
    REQUIRE(transport.closes==1&&device.opens==2&&device.closes==2);
    REQUIRE(host.generation()==0&&!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Live));
    REQUIRE(host.capture_live_once()==vc::CaptureStatus::Denied);
    REQUIRE(host.reload(5000).generation==5);
    REQUIRE(host.start_live(live_confirm,"fixture-asr",std::make_unique<HostTransport>(transport),
                            std::make_unique<HostPlayback>(sink),true)!=lr::LiveStatus::Ok);

    clock.now=6000;host.sweep();
    REQUIRE(host.generation()==0&&!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Asr));
    clock.now=6001;REQUIRE(host.reload(100).generation==6);
    {std::ofstream out(dir.root/"settings.cfg",std::ios::binary|std::ios::trunc);out<<"bad";}
    REQUIRE(host.reload(100).generation==0&&!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Asr));
    REQUIRE(store.save(cfg).ok()&&host.reload(100).generation==8);
    clock.now=6000;REQUIRE(host.generation()==0);
    clock.now=7000;REQUIRE(host.reload(100).generation==0&&!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Asr));
}

// The aggregate's third consumer is the real offline association Worker
// boundary, not a second read or a test stub standing in for its host.
static void shared_association_generation(){
    namespace ar=hagemi::agent_runtime;
    namespace pa=hagemi::ipc::product_association;
    namespace fixture=hagemi::ai::fixture;
    namespace ai=hagemi::ai;
    using Owner=hagemi::ai_backend::OfflineAgentVoiceOwner;
    HostSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();
    cfg.ai_features_enabled=true;cfg.cloud_calls_enabled=true;cfg.voice_input_enabled=true;cfg.live_companion_enabled=true;
    cfg.provider=hagemi::app_settings::ProviderChoice::GeminiApi;cfg.model_id="fixture-gemini";
    REQUIRE(store.save(cfg).ok());
    struct Clock final:ar::ac::IClock{
        std::atomic<std::uint64_t> now{1000};
        const std::thread::id owner=std::this_thread::get_id();
        mutable unsigned reads=0;
        mutable bool armed=false;
        std::function<void()> after_read;
        std::uint64_t now_ms()const noexcept override{
            // Only owner thread arms or reads these fields. Independent
            // timer samples cannot perturb the precise post-read hook.
            if(std::this_thread::get_id()==owner&&armed&&++reads==3){
                armed=false;after_read();
            }
            return now.load();
        }
    } clock;
    struct Transport final:ph::IHttpTransport{
        std::mutex mu;std::condition_variable cv;
        bool block=false,release=false,entered=false;
        const ph::CancelToken* token=nullptr;
        std::atomic<unsigned> calls{0};
        ph::HttpResponse execute(const ph::ValidatedHttpRequest& req,const ph::CancelToken& cancel)override{
            ++calls;
            auto response=fixture::FixtureTransport{}.execute(req,cancel);
            std::unique_lock<std::mutex> lock(mu);
            if(block){
                token=&cancel;entered=true;cv.notify_all();
                REQUIRE(cv.wait_for(lock,std::chrono::seconds(4),[&]{return release;}));
                REQUIRE(cancel.is_cancelled());token=nullptr;block=false;cv.notify_all();
            }
            return response;
        }
    };
    CaptureFixture device;
    auto transport=std::make_shared<Transport>();
    auto planner=[](const std::string&,const std::atomic_bool&){return std::string(R"({"tool":"calculate","op":"add","a":20,"b":22})");};
    Owner host(clock,store,device,planner,true,transport);
    REQUIRE(!host.association_enabled()&&!host.submit_association("ai",500)&&transport->calls==0);
    // First owner sample revokes association; second is read-start;
    // third is post-read. Change the actual file before any publication.
    clock.after_read=[&]{REQUIRE(store.save(hagemi::app_settings::AppSettings::safe_defaults()).ok());};
    clock.armed=true;clock.reads=0;
    auto first=host.reload(5000);
    REQUIRE(!clock.armed&&first.generation==1&&first.association==ai::WorkerReloadStatus::Applied);
    REQUIRE(!store.load().settings.ai_features_enabled);
    REQUIRE(host.agent_enabled()&&host.voice_enabled(vs::SessionKind::Asr)&&host.association_enabled());
    pa::FocusObservation obs{1,1000,1,4,5,pa::DesktopState::NormalUnlocked,
                             pa::FieldState::OrdinaryText,pa::PrivacyState::NormalWindow,true};
    REQUIRE(host.observe_association(obs)==pa::FocusDecision::Authorized&&host.submit_association("ai",500));
    std::vector<std::string> candidates;
    std::optional<pa::HostSelectionLease::DisplayTicket> display;
    wait_bounded([&]{display=host.poll_association(candidates);return display.has_value();});
    REQUIRE(candidates==std::vector<std::string>({"AI 助手","AI 输入法"})&&transport->calls==1);
    const auto selected=host.select_association(*display,0,true);REQUIRE(selected);
    auto off=host.reload(5000);
    REQUIRE(off.generation==2&&off.association==ai::WorkerReloadStatus::Disabled);
    std::string text="stale";REQUIRE(!host.consume_association(*selected,text)&&text.empty());
    REQUIRE(!host.association_enabled()&&!host.agent_enabled()&&!host.voice_enabled(vs::SessionKind::Asr));
    REQUIRE(store.save(cfg).ok()&&host.reload(100).generation==3);
    obs.sequence++;obs.focus_instance++;
    REQUIRE(host.observe_association(obs)==pa::FocusDecision::Authorized);
    {std::lock_guard<std::mutex> lock(transport->mu);transport->block=true;}
    REQUIRE(host.submit_association("ai",500));
    {std::unique_lock<std::mutex> lock(transport->mu);
        REQUIRE(transport->cv.wait_for(lock,std::chrono::seconds(3),[&]{return transport->entered;}));}
    // Expire the common setting generation while focus and host reply TTL
    // are independently still future; no host sweep/poll before token.
    clock.now=1100;
    wait_bounded([&]{std::lock_guard<std::mutex> lock(transport->mu);
        return transport->token&&transport->token->is_cancelled();});
    {std::lock_guard<std::mutex> lock(transport->mu);transport->release=true;}transport->cv.notify_all();
    wait_bounded([&]{std::lock_guard<std::mutex> lock(transport->mu);return !transport->block;});
    REQUIRE(host.generation()==0&&!host.association_enabled()&&!host.agent_enabled()&&
            !host.voice_enabled(vs::SessionKind::Asr));
    candidates={"stale"};REQUIRE(!host.poll_association(candidates)&&candidates.empty());
    clock.now=1101;REQUIRE(host.reload(500).generation==4);
    obs.sequence++;obs.focus_instance++;obs.sampled_at_ms=1101;
    REQUIRE(host.observe_association(obs)==pa::FocusDecision::Authorized&&host.submit_association("ai",500));
    wait_bounded([&]{display=host.poll_association(candidates);return display.has_value();});
    REQUIRE(transport->calls==3);
    auto fresh=host.select_association(*display,0,true);REQUIRE(fresh);
    REQUIRE(host.consume_association(*fresh,text)&&text=="AI 助手");
    REQUIRE(!host.consume_association(*fresh,text)&&text.empty());
    host.revoke();REQUIRE(!host.association_enabled());
}

// The independent aggregate idle path cancels a blocked ASR callback and
// closes a separately active Live capture without any host input or sweep.
static void shared_aggregate_idle_expiry(){
    namespace ar=hagemi::agent_runtime;
    namespace ab=hagemi::ai_backend;
    HostSettingsDirectory dir;
    hagemi::app_settings::AppSettingsStore store(dir.root,dir.root/"settings.cfg");
    auto cfg=hagemi::app_settings::AppSettings::safe_defaults();
    cfg.ai_features_enabled=true;cfg.cloud_calls_enabled=true;
    cfg.voice_input_enabled=true;cfg.live_companion_enabled=true;
    cfg.provider=hagemi::app_settings::ProviderChoice::GeminiApi;cfg.model_id="fixture-asr";
    REQUIRE(store.save(cfg).ok());
    struct Clock final:ar::ac::IClock{
        std::atomic<std::uint64_t> now{1000};
        std::uint64_t now_ms()const noexcept override{return now.load();}
    } clock;
    CaptureFixture device;device.frames.assign(4,{1,2,3,4});
    HostTransportState transport;HostPlaybackState sink;
    auto blocked=std::make_shared<BlockingExchange>();
    ab::OfflineAgentVoiceOwner host(clock,store,device,{},true,{},
                                    ab::AggregateExpiryMode::IndependentIdleTimer);
    REQUIRE(host.reload(100).generation==1);
    vs::SessionConfig asr;asr.kind=vs::SessionKind::Asr;asr.locale="zh-CN";
    asr.max_frames=128;asr.max_duration_ms=10000;
    auto live=asr;live.kind=vs::SessionKind::Live;
    vs::HostContext ctx;ctx.session_id="fixture";ctx.focus_id="fixture_focus";
    ctx.permission_epoch=1;ctx.revision=1;ctx.asr_permission_granted=true;ctx.live_permission_granted=true;
    REQUIRE(host.configure_voice(asr)==vs::VoiceStatus::Ok&&host.configure_voice(live)==vs::VoiceStatus::Ok);
    REQUIRE(host.update_voice_context(ctx)==vs::VoiceStatus::Ok);
    vs::SessionConfirmation a,l;
    REQUIRE(host.confirm_voice(vs::SessionKind::Asr,a)==vs::VoiceStatus::Ok);
    REQUIRE(host.start_asr(a,"fixture-asr",blocked,true)==vc::CaptureStatus::Ready);
    REQUIRE(host.capture_asr_once()==vc::CaptureStatus::Frame&&host.finish_asr()==BatchStatus::Ok);
    {std::unique_lock<std::mutex> lock(blocked->mu);
        REQUIRE(blocked->cv.wait_for(lock,std::chrono::seconds(3),[&]{return blocked->entered;}));}
    REQUIRE(host.confirm_voice(vs::SessionKind::Live,l)==vs::VoiceStatus::Ok);
    REQUIRE(host.start_live(l,"fixture-asr",std::make_unique<HostTransport>(transport),
                            std::make_unique<HostPlayback>(sink),true)==lr::LiveStatus::Ok);
    transport.incoming.push_back({0,R"({"setupComplete":{}})"});
    REQUIRE(host.receive_live_once()==lr::LiveStatus::Ok&&host.begin_live_capture()==vc::CaptureStatus::Ready);
    REQUIRE(device.opens==2&&device.closes==1&&!blocked->cancellation_requested());
    clock.now=1100;
    // Only the real cancellable token and the synthetic capture's atomic
    // close count are observed here; no host method can cause the expiry.
    wait_bounded([&]{return blocked->cancellation_requested()&&device.closes==2;});
    REQUIRE(host.generation()==0&&transport.closes==1&&!host.poll_asr());
    REQUIRE(host.capture_live_once()==vc::CaptureStatus::Denied);
    clock.now=1101;REQUIRE(host.reload(100).generation==2);
    // The old physical exchange remains owned, even after fresh settings.
    vs::SessionConfirmation next;
    REQUIRE(host.confirm_voice(vs::SessionKind::Asr,next)==vs::VoiceStatus::Ok);
    auto fresh=std::make_shared<Exchange>();
    REQUIRE(host.start_asr(next,"fixture-asr",fresh,true)==vc::CaptureStatus::Denied);
    blocked->release();wait_bounded([&]{return host.retire_asr();});
    REQUIRE(blocked->cancelled&&!host.poll_asr()&&device.closes==2);
    REQUIRE(host.start_asr(next,"fixture-asr",fresh,true)==vc::CaptureStatus::Ready);
    // Clock rollback also retires an active capture without a caller tick.
    clock.now=1100;wait_bounded([&]{return device.closes==3;});
    REQUIRE(host.generation()==0);clock.now=1200;
    REQUIRE(host.reload(100).generation==0&&!host.voice_enabled(vs::SessionKind::Asr));
}

int main(){shared_aggregate_idle_expiry();shared_association_generation();shared_agent_voice_generation();integrated_settings_voice_host();settings_revoke_blocked_exchange();shared_asr_live_arbiter();capture_driver_success(false);capture_driver_success(true);capture_driver_failures();capture_driver_cancel_exchange();codec();batch();cancellation(true);cancellation(false);async_owner();async_cancel(false);async_cancel(true);async_focus_loss();std::cout<<"offline ASR wire + bounded consent/cancellation batch PASS\n";}
