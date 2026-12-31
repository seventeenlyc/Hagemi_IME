#include "association_wire.hpp"
#include <cstdlib>
#include <iostream>
using namespace hagemi::ipc::product_association;
#define REQUIRE(x) do { if(!(x)){std::cerr<<"association check failed at "<<__LINE__<<"\n";std::abort();} } while(false)

static Request req(){
    Request r; r.stamp={71,2,3};r.session_id=4;r.revision_id=5;r.request_seq=6;
    r.request_id="fixture-6";r.pinyin="ni'hao";return r;
}
static pr::RuntimeResult result(const Request& r){
    pr::RuntimeResult v;v.ok=true;v.instance_id=r.stamp.instance_id;
    v.config_generation=r.stamp.config_generation;v.context_generation=r.stamp.context_generation;
    v.session_id=r.session_id;v.revision_id=r.revision_id;v.request_seq=r.request_seq;
    v.expires_at_ms=10250;v.candidates={"你好","您好"};return v;
}
static bool receive(ReplyGate& gate,const Request& r,std::string_view wire,
                    Reply& out,std::uint64_t now=1050){
    return gate.receive(wire,r.stamp,r.session_id,r.revision_id,r.request_seq,r.request_id,now,out);
}
int main(){
    auto r=req();
    std::string wire;
    REQUIRE(encode_request(SuggestionRole::AuthorizedSuggestion,r,wire));
    REQUIRE(wire=="HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 ni'hao");
    Request decoded;
    REQUIRE(!decode_request(SuggestionRole::Denied,wire,decoded)&&decoded.pinyin.empty());
    REQUIRE(decode_request(SuggestionRole::AuthorizedSuggestion,wire,decoded));
    REQUIRE(detail::same_binding(r,decoded)&&r.pinyin==decoded.pinyin);
    const std::string exact=wire;
    REQUIRE(!encode_request(SuggestionRole::Denied,r,wire)&&wire.empty());
    for(const auto* bad:{
        "HAGEMI-ASSOC/1 S 071 2 3 4 5 6 fixture-6 nihao",
        "HAGEMI-ASSOC/1 S 0 2 3 4 5 6 fixture-6 nihao",
        "HAGEMI-ASSOC/1 S 18446744073709551616 2 3 4 5 6 fixture-6 nihao",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 nihao trailing",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 nihao ",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6  nihao",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 ni\thao",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 ni\nhao",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 'ni",
        "HAGEMI-ASSOC/1 S 71 2 3 4 5 6 fixture-6 ni''hao",
        "HAGEMI-ASSOC/1 RELOAD 71 2 3 4 5 6 fixture-6 nihao"})
        REQUIRE(!decode_request(SuggestionRole::AuthorizedSuggestion,bad,decoded)&&decoded.pinyin.empty());
    auto nul=exact;nul.push_back('\0');nul+="foo";
    REQUIRE(!decode_request(SuggestionRole::AuthorizedSuggestion,nul,decoded));
    REQUIRE(!decode_request(SuggestionRole::AuthorizedSuggestion,std::string(kMaxRequestBytes+1,'a'),decoded));
    auto v=result(r);
    REQUIRE(encode_reply(r,v,10000,wire));
    REQUIRE(wire=="HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 2 e4bda0e5a5bd e682a8e5a5bd");
    const std::string good=wire;
    Reply out;
    ReplyGate gate(r,1000,1500);
    REQUIRE(receive(gate,r,good,out)&&out.candidates==v.candidates&&out.expires_at_host_ms==1250&&!out.direct_commit_allowed);
    REQUIRE(!receive(gate,r,good,out)&&out.candidates.empty());
    ReplyGate capped(r,1000,1100);
    REQUIRE(receive(capped,r,good,out)&&out.expires_at_host_ms==1100);
    // Response TTL is conservatively anchored to request start, not receipt.
    ReplyGate late(r,1000,1500);
    REQUIRE(!receive(late,r,good,out,1250)&&out.candidates.empty());
    ReplyGate rollback(r,1000,1500);
    REQUIRE(!receive(rollback,r,good,out,999));
    auto changed=r;changed.stamp.context_generation++;
    ReplyGate newfocus(r,1000,1500);
    REQUIRE(!receive(newfocus,changed,good,out)&&out.candidates.empty());
    changed=r;changed.revision_id++;
    ReplyGate newrevision(r,1000,1500);
    REQUIRE(!receive(newrevision,changed,good,out));
    // A newer request within the same revision supersedes an already encoded reply.
    auto newer=r;newer.request_seq++;newer.request_id="fixture-7";
    ReplyGate replaced(r,1000,1500), current(newer,1000,1500);
    REQUIRE(!receive(replaced,newer,good,out)&&out.candidates.empty());
    REQUIRE(!receive(replaced,r,good,out));
    ReplyGate wrong_id(r,1000,1500);
    changed=r;changed.request_id="other-id";
    REQUIRE(!receive(wrong_id,changed,good,out));
    ReplyGate wrong_session(r,1000,1500);
    changed=r;changed.session_id++;
    REQUIRE(!receive(wrong_session,changed,good,out));
    REQUIRE(encode_reply(newer,result(newer),10000,wire));
    REQUIRE(receive(current,newer,wire,out)&&out.candidates==v.candidates);
    REQUIRE(!receive(current,newer,wire,out)&&out.candidates.empty());
    ReplyGate oversize(r,1000,1500);
    REQUIRE(!receive(oversize,r,std::string(kMaxReplyBytes+1,'a'),out)&&out.candidates.empty());
    // Three distinct candidates each at both UTF-8 byte and codepoint limits.
    auto max_result=result(r);
    max_result.candidates.clear();
    for(const std::string ch:{"𠀀","𠀁","𠀂"}){
        std::string candidate;
        for(std::size_t i=0;i<pw::WireLimits::kMaxCandidateCodepoints;++i)candidate+=ch;
        REQUIRE(candidate.size()==pw::WireLimits::kMaxCandidateBytes);
        max_result.candidates.push_back(candidate);
    }
    REQUIRE(encode_reply(r,max_result,10000,wire));
    ReplyGate max_gate(r,1000,1500);
    REQUIRE(receive(max_gate,r,wire,out)&&out.candidates==max_result.candidates);
    ReplyGate stale(r,1000,1500);
    changed=r;changed.stamp.instance_id++;
    REQUIRE(!receive(stale,changed,good,out));
    ReplyGate stalegen(r,1000,1500);
    changed=r;changed.stamp.config_generation++;
    REQUIRE(!receive(stalegen,changed,good,out));
    ReplyGate overflow(r,std::numeric_limits<std::uint64_t>::max()-10,
                      std::numeric_limits<std::uint64_t>::max());
    REQUIRE(!receive(overflow,r,good,out,std::numeric_limits<std::uint64_t>::max()-5));
    for(const auto* bad:{
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 7 fixture-6 250 2 e4bda0e5a5bd e682a8e5a5bd",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-7 250 2 e4bda0e5a5bd e682a8e5a5bd",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 5001 1 e4bda0e5a5bd",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 0 1 e4bda0e5a5bd",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 4 41 42 43 44",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 2 41 41",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 1 00",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 1 c080",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 1 e2808b",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 1 4A",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 1 4",
        "HAGEMI-ASSOC/1 R 71 2 3 4 5 6 fixture-6 250 1 41 extra"}){
        ReplyGate badgate(r,1000,1500);
        REQUIRE(!receive(badgate,r,bad,out)&&out.candidates.empty());
        REQUIRE(!receive(badgate,r,good,out));
    }
    v.direct_commit_allowed=true;
    REQUIRE(!encode_reply(r,v,10000,wire)&&wire.empty());
    v.direct_commit_allowed=false;v.config_generation++;
    REQUIRE(!encode_reply(r,v,10000,wire)&&wire.empty());
    v=result(r);v.request_seq++;
    REQUIRE(!encode_reply(r,v,10000,wire)&&wire.empty());
    v=result(r);v.candidates.push_back("你好");
    REQUIRE(!encode_reply(r,v,10000,wire)&&wire.empty());
    v=result(r);v.candidates.clear();
    REQUIRE(encode_reply(r,v,10000,wire));
    ReplyGate empty(r,1000,1500);
    REQUIRE(receive(empty,r,wire,out)&&out.candidates.empty()&&!out.direct_commit_allowed);
    REQUIRE(!encode_reply(r,v,10250,wire)&&wire.empty());
    std::cout<<"association exact authority, strict framing, conservative TTL and one use PASS\n";
}
