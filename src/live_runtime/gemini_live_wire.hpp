#pragma once
// Offline BidiGenerateContent frame codec. No sockets, microphone, actual
// playback, external services, credentials, model calls, or real user input.
#include "provider_wire/provider_wire_adapter.hpp"
#include "provider_http/provider_http_types.hpp"
#include "voice_session/voice_session_types.hpp"
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace hagemi::live_runtime {
namespace pw=hagemi::provider_wire;
namespace ph=hagemi::provider_http;
namespace vs=hagemi::voice_session;
inline constexpr std::string_view kLiveHost="generativelanguage.googleapis.com";
inline constexpr std::string_view kLivePath="/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
inline constexpr std::size_t kMaxInputBytes=3200;
inline constexpr std::size_t kMaxOutputPartBytes=4800; // 100ms at 24kHz, PCM16 mono
inline constexpr std::size_t kMaxOutputMessageBytes=2*kMaxOutputPartBytes;
inline constexpr std::size_t kMaxJsonBytes=16384;

inline void wipe_audio(std::vector<std::uint8_t>& bytes) noexcept {
    volatile std::uint8_t* p=bytes.data();
    for(std::size_t i=0;i<bytes.size();++i)p[i]=0;
    bytes.clear();
}

namespace detail {
inline std::string base64(const std::vector<std::uint8_t>& bytes) {
    constexpr char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;out.reserve(4*((bytes.size()+2)/3));
    for(std::size_t i=0;i<bytes.size();i+=3){
        const auto remain=bytes.size()-i;
        const std::uint32_t v=(std::uint32_t(bytes[i])<<16)|(remain>1?std::uint32_t(bytes[i+1])<<8:0U)|
            (remain>2?std::uint32_t(bytes[i+2]):0U);
        out.push_back(alphabet[(v>>18)&63U]);out.push_back(alphabet[(v>>12)&63U]);
        out.push_back(remain>1?alphabet[(v>>6)&63U]:'=');out.push_back(remain>2?alphabet[v&63U]:'=');
    }return out;
}
inline int digit(unsigned char c) noexcept {
    if(c>='A'&&c<='Z')return c-'A';
    if(c>='a'&&c<='z')return c-'a'+26;
    if(c>='0'&&c<='9')return c-'0'+52;
    if(c=='+')return 62;
    if(c=='/')return 63;
    return -1;
}
// Canonical Base64 only, including zero padding bits. No unbounded allocation.
inline bool append_decoded(const std::string& s,std::vector<std::uint8_t>& out) {
    if(s.empty()||s.size()%4||s.size()>4*((kMaxOutputPartBytes+2)/3))return false;
    const auto before=out.size();
    for(std::size_t i=0;i<s.size();i+=4) {
        const bool last=i+4==s.size();
        const int a=digit(s[i]),b=digit(s[i+1]);
        if(a<0||b<0)return false;
        if(s[i+2]=='='){
            if(!last||s[i+3]!='='||(b&15)!=0)return false;
            out.push_back(static_cast<std::uint8_t>((a<<2)|(b>>4)));continue;
        }
        const int c=digit(s[i+2]);if(c<0)return false;
        out.push_back(static_cast<std::uint8_t>((a<<2)|(b>>4)));
        if(s[i+3]=='='){
            if(!last||(c&3)!=0)return false;
            out.push_back(static_cast<std::uint8_t>((b<<4)|(c>>2)));continue;
        }
        const int d=digit(s[i+3]);if(d<0)return false;
        out.push_back(static_cast<std::uint8_t>((b<<4)|(c>>2)));
        out.push_back(static_cast<std::uint8_t>((c<<6)|d));
    }
    const auto n=out.size()-before;
    return n>0&&n<=kMaxOutputPartBytes&&n%2==0&&out.size()<=kMaxOutputMessageBytes;
}
// Same bounded provider JSON limits, with a larger audio string allocation
// alone. Keys, depth, array/object sizes, duplicate-key and node caps unchanged.
struct LiveBoundsSax:pw::detail::StrictBoundsSax {
    bool string(string_t& s) override {
        if(!register_value())return false;
        ++string_count;
        if(string_count>pw::WireLimits::kMaxStringCount||s.size()>4*((kMaxOutputPartBytes+2)/3))
            return fail(pw::WireError::JsonStringLimitExceeded);
        return true;
    }
};
inline bool parse(const std::string& raw,nlohmann::json& root){
    if(raw.empty()||raw.size()>kMaxJsonBytes||raw.find('\0')!=std::string::npos)return false;
    LiveBoundsSax sax;
    if(!nlohmann::json::sax_parse(raw,&sax)||sax.error!=pw::WireError::Ok)return false;
    root=nlohmann::json::parse(raw,nullptr,false);
    return !root.is_discarded();
}
inline bool usage_ok(const nlohmann::json& usage){
    if(!pw::detail::has_only_keys(usage,{"promptTokenCount","cachedContentTokenCount","responseTokenCount",
        "toolUsePromptTokenCount","thoughtsTokenCount","totalTokenCount","promptTokensDetails",
        "cacheTokensDetails","responseTokensDetails","toolUsePromptTokensDetails"}))return false;
    for(auto it=usage.begin();it!=usage.end();++it){
        if(it.key().find("Details")!=std::string::npos){
            if(!it->is_array())return false;
            for(const auto& v:*it){
                if(!pw::detail::has_only_keys(v,{"modality","tokenCount"})||v.size()!=2||
                    !v["modality"].is_string()||!pw::detail::is_non_negative_int(v["tokenCount"]))return false;
                const auto& modality=v["modality"].get_ref<const std::string&>();
                if(modality!="TEXT"&&modality!="AUDIO"&&modality!="MODALITY_UNSPECIFIED")return false;
                if(v["tokenCount"].get<std::uint64_t>()>1000000U)return false;
            }
        }else if(!pw::detail::is_non_negative_int(*it)||it->get<std::uint64_t>()>1000000U)return false;
    }
    return true;
}
} // namespace detail

inline bool setup_message(const std::string& model,std::string& out) noexcept {
    ph::wipe_string(out);
    if(!pw::is_valid_gemini_model(model))return false;
    try {
        const auto id=model.compare(0,7,"models/")==0?model:"models/"+model;
        const nlohmann::json root={{"setup",{{"model",id},
            {"generationConfig",{{"responseModalities",nlohmann::json::array({"AUDIO"})}}},
            {"realtimeInputConfig",{{"automaticActivityDetection",{{"disabled",true}}},
                                    {"activityHandling","START_OF_ACTIVITY_INTERRUPTS"}}}}}};
        out=root.dump();return true;
    }catch(...){ph::wipe_string(out);return false;}
}
inline constexpr std::string_view kActivityStart=R"({"realtimeInput":{"activityStart":{}}})";
inline constexpr std::string_view kActivityEnd=R"({"realtimeInput":{"activityEnd":{}}})";
inline bool audio_message(const std::vector<std::uint8_t>& pcm,std::string& out) noexcept {
    ph::wipe_string(out);
    if(pcm.empty()||pcm.size()>kMaxInputBytes||pcm.size()%2)return false;
    try{
        auto encoded=detail::base64(pcm);
        struct Wipe{std::string& s;~Wipe(){ph::wipe_string(s);}} wipe{encoded};
        out=R"({"realtimeInput":{"audio":{"mimeType":"audio/pcm;rate=16000","data":")";
        out+=encoded;out+=R"("}}})";return true;
    }catch(...){ph::wipe_string(out);return false;}
}
enum class EventKind { Invalid, SetupComplete, Usage, Content, GoAway };
struct LiveEvent {
    EventKind kind=EventKind::Invalid;
    bool interrupted=false,generation_complete=false,turn_complete=false;
    std::vector<std::uint8_t> pcm;
    LiveEvent()=default;
    LiveEvent(const LiveEvent&)=delete;
    LiveEvent& operator=(const LiveEvent&)=delete;
    LiveEvent(LiveEvent&& other) noexcept:kind(other.kind),interrupted(other.interrupted),
        generation_complete(other.generation_complete),turn_complete(other.turn_complete),pcm(std::move(other.pcm)){}
    ~LiveEvent(){wipe_audio(pcm);}
};

inline LiveEvent parse_server_message(const std::string& raw) noexcept {
    try{
        nlohmann::json root;
        if(!detail::parse(raw,root)||!pw::detail::has_only_keys(root,{"setupComplete","serverContent","usageMetadata","goAway"})||root.empty())return {};
        if(const auto* usage=pw::detail::find_field(root,"usageMetadata");usage&&!detail::usage_ok(*usage))return {};
        if(const auto* setup=pw::detail::find_field(root,"setupComplete")){
            if(root.size()!=1||!setup->is_object()||!setup->empty())return {};
            LiveEvent e;e.kind=EventKind::SetupComplete;return e;
        }
        if(const auto* away=pw::detail::find_field(root,"goAway")){
            if(root.size()!=1||!pw::detail::has_only_keys(*away,{"timeLeft"})||away->size()!=1||
                !(*away)["timeLeft"].is_string()||(*away)["timeLeft"].get_ref<const std::string&>().size()>32)return {};
            LiveEvent e;e.kind=EventKind::GoAway;return e;
        }
        const auto* c=pw::detail::find_field(root,"serverContent");
        if(!c) {if(root.size()==1&&root.contains("usageMetadata")){LiveEvent e;e.kind=EventKind::Usage;return e;}return {};}
        if(!pw::detail::has_only_keys(*c,{"modelTurn","generationComplete","turnComplete","interrupted","interactionStatus"})||c->empty())return {};
        LiveEvent e;e.kind=EventKind::Content;
        for(const auto key:{"generationComplete","turnComplete","interrupted"}){
            if(const auto* v=pw::detail::find_field(*c,key)){
                if(!v->is_boolean())return {};
                const auto b=v->get<bool>();
                if(std::string_view(key)=="generationComplete")e.generation_complete=b;
                else if(std::string_view(key)=="turnComplete")e.turn_complete=b;
                else e.interrupted=b;
            }
        }
        if(const auto* state=pw::detail::find_field(*c,"interactionStatus")){
            if(!e.turn_complete||!state->is_string()||(*state!="IDLE"&&*state!="IN_PROGRESS"))return {};
            // No background proactivity is enabled. Only a finished idle turn is admitted.
            if(*state=="IN_PROGRESS")return {};
        }
        if(const auto* turn=pw::detail::find_field(*c,"modelTurn")){
            if(e.interrupted||!pw::detail::has_only_keys(*turn,{"role","parts"}))return {};
            if(const auto* role=pw::detail::find_field(*turn,"role");role&&*role!="model")return {};
            const auto* parts=pw::detail::find_field(*turn,"parts");
            if(!parts||!parts->is_array()||parts->empty()||parts->size()>2)return {};
            for(const auto& part:*parts){
                if(!pw::detail::has_only_keys(part,{"inlineData"})||part.size()!=1)return {};
                const auto& blob=part["inlineData"];
                if(!pw::detail::has_only_keys(blob,{"mimeType","data"})||blob.size()!=2||
                    blob["mimeType"]!="audio/pcm;rate=24000"||!blob["data"].is_string()||
                    !detail::append_decoded(blob["data"].get_ref<const std::string&>(),e.pcm))return {};
            }
        }
        if(e.pcm.empty()&&!e.generation_complete&&!e.turn_complete&&!e.interrupted)return {};
        return e;
    }catch(...){return {};}
}
} // namespace hagemi::live_runtime
