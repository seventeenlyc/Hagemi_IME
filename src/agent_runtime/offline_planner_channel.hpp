#pragma once

#include "async_local_agent.hpp"
#include <array>
#include <charconv>
#include <chrono>
#include <string_view>

namespace hagemi::agent_runtime::planner_channel {

inline constexpr std::string_view kVersion="HAGEMI-AGENT-PLAN/1";
inline constexpr std::size_t kMaxFrameBytes=2304; // under native 4096 byte message cap
inline constexpr unsigned kIoBudgetMs=1500;
enum class Direction { Request, Reply };
struct Binding {
    std::uint64_t instance=0,sequence=0;
    bool complete()const noexcept{return instance&&sequence;}
};
inline bool same(Binding a,Binding b)noexcept{
    return a.complete()&&a.instance==b.instance&&a.sequence==b.sequence;
}
inline void wipe(std::string& value)noexcept{
    volatile char* p=value.empty()?nullptr:&value[0];
    for(std::size_t i=0;i<value.size();++i)p[i]=0;
    value.clear();
}
struct Wipe {
    std::string& value;
    ~Wipe(){wipe(value);}
};

inline bool valid_payload(Direction d,const std::string& s)noexcept{
    const auto max=d==Direction::Request?AsyncLocalAgent::kMaxInstructionBytes:kMaxPlanBytes;
    return ac::is_strict_utf8_text(s,max,false,true);
}
inline bool number(std::string_view s,std::uint64_t& out)noexcept{
    out=0;
    if(s.empty()||s.size()>20||(s.size()>1&&s.front()=='0'))return false;
    for(char c:s)if(c<'0'||c>'9')return false;
    const auto r=std::from_chars(s.data(),s.data()+s.size(),out);
    return r.ec==std::errc{}&&r.ptr==s.data()+s.size()&&out;
}
inline int digit(char c)noexcept{
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    return -1;
}
inline bool tokens(std::string_view raw,std::array<std::string_view,5>& fields)noexcept{
    if(raw.empty()||raw.size()>kMaxFrameBytes)return false;
    std::size_t start=0,n=0;
    for(std::size_t i=0;i<=raw.size();++i){
        if(i==raw.size()||raw[i]==' '){
            if(i==start||n==fields.size())return false;
            fields[n++]=raw.substr(start,i-start);start=i+1;
        }else{
            const auto c=static_cast<unsigned char>(raw[i]);
            if(c<0x21||c>0x7e)return false;
        }
    }
    return n==fields.size();
}
// Only an already authenticated fixture peer may carry these frames. Binding
// identifies a transport request; it is not the in-process PlannerTicket,
// host focus, selection, approval, configuration, or execution authority.
inline bool encode(Direction d,Binding b,const std::string& payload,std::string& out)noexcept{
    wipe(out);
    if(!b.complete()||!valid_payload(d,payload))return false;
    try{
        out.assign(kVersion);out+=d==Direction::Request?" Q ":" R ";
        out+=std::to_string(b.instance);out+=' ';out+=std::to_string(b.sequence);out+=' ';
        constexpr char hex[]="0123456789abcdef";
        for(const auto ch:payload){const auto c=static_cast<unsigned char>(ch);out+=hex[c>>4];out+=hex[c&15];}
        if(out.size()<=kMaxFrameBytes)return true;
    }catch(...){}
    wipe(out);return false;
}
inline bool decode(Direction d,std::string_view raw,Binding& binding,std::string& payload)noexcept{
    binding={};wipe(payload);
    std::array<std::string_view,5> f{};
    Binding parsed{};
    const auto max=d==Direction::Request?AsyncLocalAgent::kMaxInstructionBytes:kMaxPlanBytes;
    if(!tokens(raw,f)||f[0]!=kVersion||f[1]!=(d==Direction::Request?"Q":"R")||
       !number(f[2],parsed.instance)||!number(f[3],parsed.sequence)||
       f[4].empty()||f[4].size()%2||f[4].size()>max*2)return false;
    try{
        payload.reserve(f[4].size()/2);
        for(std::size_t i=0;i<f[4].size();i+=2){
            const int a=digit(f[4][i]),b=digit(f[4][i+1]);
            if(a<0||b<0){wipe(payload);return false;}
            payload.push_back(static_cast<char>((a<<4)|b));
        }
        if(valid_payload(d,payload)){binding=parsed;return true;}
    }catch(...){}
    wipe(payload);return false;
}

class IOfflinePlannerTransport {
public:
    virtual ~IOfflinePlannerTransport()=default;
    // One physical transaction, bounded and cooperative; test/native pipe
    // only. No transport may reinterpret input as a command or grant.
    virtual bool transact(std::string_view request,std::string& response,
                          const std::atomic_bool& cancelled)=0;
    virtual void close()noexcept=0;
};

// This callback sits inside the joined AsyncLocalAgent worker. It retains a
// private channel instance and exact monotonic sequence, not a user-issued
// ticket. Correlation is transport-local; the existing host independently
// validates the actual one-use planner ticket, deadline and approval.
class OfflinePlannerExchange final {
public:
    explicit OfflinePlannerExchange(std::unique_ptr<IOfflinePlannerTransport> transport,
                                    bool isolated_fixture_enabled=false)
        :transport_(std::move(transport)),instance_(allocate_instance()),
         enabled_(isolated_fixture_enabled&&instance_!=0&&static_cast<bool>(transport_)){}
    ~OfflinePlannerExchange(){close();}
    OfflinePlannerExchange(const OfflinePlannerExchange&)=delete;
    OfflinePlannerExchange& operator=(const OfflinePlannerExchange&)=delete;

    std::string exchange(const std::string& instruction,const std::atomic_bool& cancelled){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!enabled_||closed_||cancelled.load()||!valid_payload(Direction::Request,instruction))return {};
        if(sequence_==(std::numeric_limits<std::uint64_t>::max)()){close_locked();return {};}
        const Binding expected{instance_,++sequence_};
        std::string req,response,plan;
        Wipe request_wipe{req},response_wipe{response};
        try{
            if(!encode(Direction::Request,expected,instruction,req)||cancelled.load())return {};
            if(!transport_->transact(req,response,cancelled)||cancelled.load()){
                close_locked();return {};
            }
            Binding reply{};
            if(!decode(Direction::Reply,response,reply,plan)||!same(reply,expected)||cancelled.load()){
                wipe(plan);close_locked();return {};
            }
            return plan;
        }catch(...){wipe(plan);close_locked();return {};}
    }
    // Call only after joining the callback owner; cancellation is signalled
    // independently through the existing AsyncLocalAgent token.
    void close()noexcept{
        std::lock_guard<std::mutex> lock(mutex_);close_locked();
    }
private:
    static std::uint64_t allocate_instance()noexcept{
        static std::atomic<std::uint64_t> counter{0};
        auto old=counter.load();
        while(old!=(std::numeric_limits<std::uint64_t>::max)()){
            if(counter.compare_exchange_weak(old,old+1))return old+1;
        }
        return 0;
    }
    void close_locked()noexcept{
        if(closed_)return;
        closed_=true;
        if(transport_)transport_->close();
    }
    std::mutex mutex_;
    std::unique_ptr<IOfflinePlannerTransport> transport_;
    const std::uint64_t instance_;
    const bool enabled_;
    std::uint64_t sequence_=0;
    bool closed_=false;
};

} // namespace hagemi::agent_runtime::planner_channel
