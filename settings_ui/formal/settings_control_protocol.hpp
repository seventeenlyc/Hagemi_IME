#pragma once
#include "settings_control_client.hpp"
#include "app_settings_codec.hpp"
#include <charconv>
#include <sstream>
#include <optional>
#include <algorithm>

namespace hagemi::settings_ui::formal {
namespace detail {
inline bool positive_number(const std::string& s,std::uint64_t& n) {
    if(s.empty()||s.size()>20||
       !std::all_of(s.begin(),s.end(),[](char c){return c>='0'&&c<='9';}))return false;
    auto a=std::from_chars(s.data(),s.data()+s.size(),n);
    return n!=0&&a.ec==std::errc{}&&a.ptr==s.data()+s.size();
}
inline int digit(char c) {return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
inline bool instance_ok(const std::string& s) {
    return s.size()==32&&std::all_of(s.begin(),s.end(),[](char c){return digit(c)>=0;});
}
inline std::optional<std::string> from_hex(const std::string& s) {
    if(s.empty()||s.size()>hagemi::app_settings::kMaxFileBytes*2||s.size()%2)return {};
    std::string out;out.reserve(s.size()/2);
    for(std::size_t i=0;i<s.size();i+=2){
        const auto hi=digit(s[i]),lo=digit(s[i+1]);
        if(hi<0||lo<0)return {};
        out+=static_cast<char>(hi*16+lo);
    }
    return out;
}
inline bool single_line(const std::string& s) {
    return !s.empty()&&s.size()<=8448&&s.find_first_of("\r\n\t") == std::string::npos;
}
inline bool known_error(const std::string& s) {
    using as=hagemi::app_settings::SettingsStatus;
    for(as status:{as::MissingFile,as::FileTooLarge,as::ShortRead,as::MalformedFormat,
                   as::UnsupportedVersion,as::UnknownField,as::DuplicateField,as::InvalidValue,
                   as::PathRejected,as::IoError,as::AtomicReplaceFailed,as::InternalError})
        if(s==hagemi::app_settings::settings_status_name(status))return true;
    return false;
}
}
inline std::optional<ReloadResponse> parse_settings_reply(const std::string& s,std::uint64_t expected,
                                                         const std::string& identity={}) {
    if(!detail::single_line(s))return {};
    std::istringstream in(s);
    std::string verb,seq,inst,gen,ok,fb,status,encoded,extra;
    std::uint64_t n=0,g=0;
    if(!(in>>verb>>seq>>inst>>gen>>ok>>fb>>status>>encoded)||(in>>extra)||
       verb!="SETTINGS"||!detail::positive_number(seq,n)||n!=expected||
       !detail::instance_ok(inst)||(!identity.empty()&&inst!=identity)||
       !detail::positive_number(gen,g))return {};
    auto data=detail::from_hex(encoded);
    if(!data)return {};
    const auto decoded=hagemi::app_settings::decode_settings(*data);
    if(!decoded.ok())return {};
    if(ok=="1"&&fb=="0"&&status=="ok")return ReloadResponse{true,g,inst,decoded.settings,false,ControlStatusCode::Ok};
    if(ok=="0"&&fb=="1"&&detail::known_error(status)&&
       decoded.settings==hagemi::app_settings::AppSettings::safe_defaults())
        return ReloadResponse{false,g,inst,decoded.settings,true,ControlStatusCode::FallbackActive};
    return {};
}
struct ParsedStatus { std::uint64_t generation; CredentialStatus state; };
inline std::optional<ParsedStatus> parse_status_reply(const std::string& s,std::uint64_t expected,
    const std::string& identity,hagemi::app_settings::ProviderChoice provider) {
    if(!detail::single_line(s)||!detail::instance_ok(identity))return {};
    std::istringstream in(s);
    std::string verb,seq,inst,gen,p,status,extra;
    std::uint64_t n=0,g=0;
    if(!(in>>verb>>seq>>inst>>gen>>p>>status)||(in>>extra)||
       verb!="STATUS"||!detail::positive_number(seq,n)||n!=expected||inst!=identity||
       !detail::positive_number(gen,g)||p!=hagemi::app_settings::provider_to_string(provider))return {};
    for(auto state:{CredentialStatus::Configured,CredentialStatus::NotConfigured,
                    CredentialStatus::NotRequired,CredentialStatus::StoreError})
        if(status==credential_status_name(state)) {
            if((provider==hagemi::app_settings::ProviderChoice::MockLocal)!=(state==CredentialStatus::NotRequired))return {};
            return ParsedStatus{g,state};
        }
    return {};
}
}
