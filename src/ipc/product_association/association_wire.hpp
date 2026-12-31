#pragma once
// Bounded transport-neutral framing for an already authenticated Worker
// and a trusted host authority. No transport, credentials, provider call,
// privacy classification or permission is minted by this codec.
#include "ai_worker/provider_worker_session.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string_view>

namespace hagemi::ipc::product_association {
namespace ai = hagemi::ai;
namespace pr = hagemi::provider_runtime;
namespace pw = hagemi::provider_wire;
namespace ph = hagemi::provider_http;
inline constexpr std::string_view kVersion="HAGEMI-ASSOC/1";
inline constexpr std::size_t kMaxRequestBytes=512;
inline constexpr std::size_t kMaxReplyBytes=1024;
inline constexpr std::uint64_t kMaxReplyTtlMs=5000;

// Roles must be assigned by a separately authenticated host channel, never
// parsed from caller data. Control words do not exist in this protocol.
enum class SuggestionRole { Denied, AuthorizedSuggestion };
using Request=ai::WorkerSuggestionRequest;

inline bool same_authority(const pr::RuntimeAuthorityStamp& a,
                           const pr::RuntimeAuthorityStamp& b) noexcept {
    return a.complete() && a.instance_id==b.instance_id &&
        a.config_generation==b.config_generation && a.context_generation==b.context_generation;
}
inline bool valid_request(const Request& r) noexcept {
    return r.stamp.complete() && r.session_id && r.revision_id && r.request_seq &&
        pw::is_valid_identifier(r.request_id,pw::WireLimits::kMaxRequestIdLen) &&
        pw::is_valid_ascii_pinyin(r.pinyin);
}

namespace detail {
template<std::size_t N>
bool tokens(std::string_view raw,std::array<std::string_view,N>& out,std::size_t& count) noexcept {
    count=0;
    if(raw.empty()||raw.front()==' '||raw.back()==' ')return false;
    std::size_t start=0;
    for(std::size_t i=0;i<=raw.size();++i){
        if(i==raw.size()||raw[i]==' '){
            if(i==start||count==N)return false;
            out[count++]=raw.substr(start,i-start);
            start=i+1;
        }else{
            const auto ch=static_cast<unsigned char>(raw[i]);
            if(ch<0x21U||ch>0x7eU)return false;
        }
    }
    return true;
}
inline bool number(std::string_view token,std::uint64_t& out,bool allow_zero=false) noexcept {
    out=0;
    if(token.empty()||token.size()>20||(token.size()>1&&token.front()=='0'))return false;
    for(const char c:token)if(c<'0'||c>'9')return false;
    const auto parsed=std::from_chars(token.data(),token.data()+token.size(),out);
    return parsed.ec==std::errc{}&&parsed.ptr==token.data()+token.size()&&(allow_zero||out!=0);
}
inline void append_number(std::string& out,std::uint64_t n){
    out+=' ';out+=std::to_string(n);
}
inline void append_binding(std::string& out,const Request& r){
    append_number(out,r.stamp.instance_id);
    append_number(out,r.stamp.config_generation);
    append_number(out,r.stamp.context_generation);
    append_number(out,r.session_id);
    append_number(out,r.revision_id);
    append_number(out,r.request_seq);
    out+=' ';out+=r.request_id;
}
template<std::size_t N>
bool decode_binding(const std::array<std::string_view,N>& f,Request& r){
    static_assert(N>=9);
    return number(f[2],r.stamp.instance_id)&&number(f[3],r.stamp.config_generation)&&
        number(f[4],r.stamp.context_generation)&&number(f[5],r.session_id)&&
        number(f[6],r.revision_id)&&number(f[7],r.request_seq)&&
        f[8].size()<=pw::WireLimits::kMaxRequestIdLen&&
        pw::is_valid_identifier(r.request_id.assign(f[8]),pw::WireLimits::kMaxRequestIdLen);
}
inline bool same_binding(const Request& a,const Request& b) noexcept {
    return same_authority(a.stamp,b.stamp)&&a.session_id==b.session_id&&
        a.revision_id==b.revision_id&&a.request_seq==b.request_seq&&a.request_id==b.request_id;
}
inline bool safe_candidate(const std::string& c) noexcept {
    return pw::is_safe_utf8_text(c,pw::WireLimits::kMaxCandidateBytes,
                                pw::WireLimits::kMaxCandidateCodepoints,true);
}
inline void append_hex(std::string& out,const std::string& text){
    constexpr char digits[]="0123456789abcdef";
    out+=' ';
    for(const auto ch:text){
        const auto b=static_cast<unsigned char>(ch);
        out+=digits[b>>4];out+=digits[b&15U];
    }
}
inline int hex_digit(char c)noexcept{
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    return -1;
}
inline bool decode_hex(std::string_view token,std::string& out){
    ph::wipe_string(out);
    if(token.empty()||token.size()%2||token.size()>2*pw::WireLimits::kMaxCandidateBytes)return false;
    out.reserve(token.size()/2);
    for(std::size_t i=0;i<token.size();i+=2){
        auto a=hex_digit(token[i]),b=hex_digit(token[i+1]);
        if(a<0||b<0){ph::wipe_string(out);return false;}
        out.push_back(static_cast<char>((a<<4)|b));
    }
    if(safe_candidate(out))return true;
    ph::wipe_string(out);return false;
}
inline bool valid_candidates(const std::vector<std::string>& c)noexcept {
    if(c.size()>pw::WireLimits::kMaxCandidates)return false;
    for(std::size_t i=0;i<c.size();++i){
        if(!safe_candidate(c[i]))return false;
        for(std::size_t j=0;j<i;++j)if(c[i]==c[j])return false;
    }
    return true;
}
inline void wipe_candidates(std::vector<std::string>& c)noexcept{
    for(auto& item:c)ph::wipe_string(item);
    c.clear();
}
}

inline bool encode_request(SuggestionRole role,const Request& r,std::string& out) noexcept {
    ph::wipe_string(out);
    if(role!=SuggestionRole::AuthorizedSuggestion||!valid_request(r))return false;
    try{
        out.reserve(kMaxRequestBytes);out.assign(kVersion);out+=" S";detail::append_binding(out,r);
        out+=' ';out+=r.pinyin;
        if(out.size()<=kMaxRequestBytes)return true;
    }catch(...){}
    ph::wipe_string(out);return false;
}
inline bool decode_request(SuggestionRole role,std::string_view raw,Request& out) noexcept {
    ph::wipe_string(out.pinyin);out={};
    if(role!=SuggestionRole::AuthorizedSuggestion||raw.size()>kMaxRequestBytes)return false;
    try{
        std::array<std::string_view,10> f{};std::size_t n=0;
        Request parsed;
        if(!detail::tokens(raw,f,n)||n!=f.size()||f[0]!=kVersion||f[1]!="S"||
            !detail::decode_binding(f,parsed)||f[9].size()>pw::WireLimits::kMaxPinyinLen)return false;
        parsed.pinyin.assign(f[9]);
        if(!valid_request(parsed)){ph::wipe_string(parsed.pinyin);return false;}
        out=std::move(parsed);ph::wipe_string(parsed.pinyin);return true;
    }catch(...){ph::wipe_string(out.pinyin);out={};return false;}
}

// The caller must first check ProviderWorkerSession::can_display_result on
// the trusted worker and pass its current monotonic timestamp. The encoded
// result has no provider host, model, credentials, raw context or direct
// insertion permission. Only the exact matching authority can be serialized.
inline bool encode_reply(const Request& request,const pr::RuntimeResult& r,
                         std::uint64_t worker_now_ms,std::string& out)noexcept{
    ph::wipe_string(out);
    if(!valid_request(request)||!r.ok||r.error!=pr::RuntimeError::None||r.direct_commit_allowed||
        !same_authority(request.stamp,{r.instance_id,r.config_generation,r.context_generation})||
        r.session_id!=request.session_id||r.revision_id!=request.revision_id||
        r.request_seq!=request.request_seq||r.expires_at_ms<=worker_now_ms||
        !detail::valid_candidates(r.candidates))return false;
    const auto ttl=(std::min)(kMaxReplyTtlMs,r.expires_at_ms-worker_now_ms);
    try{
        out.reserve(kMaxReplyBytes);out.assign(kVersion);out+=" R";detail::append_binding(out,request);
        detail::append_number(out,ttl);detail::append_number(out,r.candidates.size());
        for(const auto& c:r.candidates)detail::append_hex(out,c);
        if(out.size()<=kMaxReplyBytes)return true;
    }catch(...){}
    ph::wipe_string(out);return false;
}

struct Reply {
    Reply()=default;
    Reply(const Reply&)=delete;
    Reply& operator=(const Reply&)=delete;
    ~Reply(){clear();}
    std::uint64_t expires_at_host_ms=0;
    std::vector<std::string> candidates;
    bool direct_commit_allowed=false; // invariant; never set true
    void clear()noexcept{detail::wipe_candidates(candidates);expires_at_host_ms=0;direct_commit_allowed=false;}
};

// One-shot exact reply gate for the trusted server-side operation. Cross-
// process steady-clock epochs are not assumed identical. Bound the result
// conservatively to the earlier of the request's local limit and request
// start + worker-reported remaining TTL (not receipt + TTL). A reply is
// only a display candidate; final selection separately rechecks authority.
// The current sequence and ID must come from the trusted owner at consumption,
// never the incoming wire or the gate snapshot; serialize with supersession.
class ReplyGate {
public:
    ReplyGate(Request request,std::uint64_t start_ms,std::uint64_t deadline_ms)
        :request_(std::move(request)),start_(start_ms),deadline_(deadline_ms){}
    ReplyGate(const ReplyGate&)=delete;
    ReplyGate& operator=(const ReplyGate&)=delete;
    ~ReplyGate(){ph::wipe_string(request_.pinyin);}
    bool receive(std::string_view raw,const pr::RuntimeAuthorityStamp& current,
                 std::uint64_t session,std::uint64_t revision,
                 std::uint64_t latest_sequence,std::string_view latest_request_id,
                 std::uint64_t now,Reply& out)noexcept{
        out.clear();
        if(consumed_)return false;
        consumed_=true;
        if(!valid_request(request_)||raw.size()>kMaxReplyBytes||
            !same_authority(current,request_.stamp)||session!=request_.session_id||
            revision!=request_.revision_id||latest_sequence!=request_.request_seq||
            latest_request_id!=request_.request_id||now<start_||deadline_<=now||deadline_<=start_)
            return false;
        try{
            std::array<std::string_view,14> f{};std::size_t n=0;
            Request binding;std::uint64_t ttl=0,count=0;
            if(!detail::tokens(raw,f,n)||n<11||f[0]!=kVersion||f[1]!="R"||
                !detail::decode_binding(f,binding)||!detail::same_binding(request_,binding)||
                !detail::number(f[9],ttl)||ttl>kMaxReplyTtlMs||
                !detail::number(f[10],count,true)||count>pw::WireLimits::kMaxCandidates||
                n!=11+count||ttl>std::numeric_limits<std::uint64_t>::max()-start_)
                return false;
            const auto expiry=(std::min)(deadline_,start_+ttl);
            if(now>=expiry)return false;
            for(std::size_t i=0;i<count;++i){
                std::string candidate;
                struct Wipe {std::string& s;~Wipe(){ph::wipe_string(s);}} wipe{candidate};
                if(!detail::decode_hex(f[11+i],candidate)){out.clear();return false;}
                out.candidates.push_back(std::move(candidate));
            }
            if(!detail::valid_candidates(out.candidates)){out.clear();return false;}
            out.expires_at_host_ms=expiry;return true;
        }catch(...){out.clear();return false;}
    }
private:
    Request request_;
    const std::uint64_t start_,deadline_;
    bool consumed_=false; // serialized by the backend owner, not an IPC capability
};
} // namespace hagemi::ipc::product_association
