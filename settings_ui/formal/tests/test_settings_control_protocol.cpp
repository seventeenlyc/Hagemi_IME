#include "settings_control_protocol.hpp"
#include <cstdlib>
#include <iostream>
#define REQUIRE(x) do {if(!(x)){std::cerr<<"failed line "<<__LINE__<<"\n";std::exit(1);}}while(0)
using namespace hagemi::settings_ui::formal;
using namespace hagemi::app_settings;
std::string hex(const std::string& s) {
    constexpr char digit[]="0123456789abcdef";std::string out;for(unsigned char c:s){out+=digit[c>>4];out+=digit[c&15];}return out;
}
int main(){
    const std::string id(32,'a'),other(32,'b');
    std::string raw;REQUIRE(encode_settings(AppSettings::safe_defaults(),raw));
    const auto row="SETTINGS 7 "+id+" 2 1 0 ok "+hex(raw);
    REQUIRE(parse_settings_reply(row,7,id).has_value());
    REQUIRE(!parse_settings_reply(row,8,id));REQUIRE(!parse_settings_reply(row,7,other));
    REQUIRE(!parse_settings_reply(row+" junk",7,id));
    REQUIRE(!parse_settings_reply("SETTINGS 7 "+id+" 2 1 1 ok "+hex(raw),7,id));
    REQUIRE(!parse_settings_reply("SETTINGS 7 "+id+" 0 1 0 ok "+hex(raw),7,id));
    REQUIRE(!parse_settings_reply("SETTINGS 7 "+id+" 2 1 0 ok "+std::string(8194,'a'),7,id));
    auto fallback=parse_settings_reply("SETTINGS 7 "+id+" 3 0 1 missing_file "+hex(raw),7,id);
    REQUIRE(fallback&&fallback->fallback&&!fallback->ok&&fallback->status_code==ControlStatusCode::FallbackActive);
    auto s=AppSettings::safe_defaults();s.ai_features_enabled=true;REQUIRE(encode_settings(s,raw));
    REQUIRE(!parse_settings_reply("SETTINGS 7 "+id+" 3 0 1 missing_file "+hex(raw),7,id));
    auto status=parse_status_reply("STATUS 8 "+id+" 3 openai_compat not_configured",8,id,ProviderChoice::OpenAiCompat);
    REQUIRE(status&&status->state==CredentialStatus::NotConfigured&&status->generation==3);
    REQUIRE(!parse_status_reply("STATUS 8 "+id+" 3 openai_compat not_required",8,id,ProviderChoice::OpenAiCompat));
    REQUIRE(!parse_status_reply("STATUS 8 "+other+" 3 openai_compat configured",8,id,ProviderChoice::OpenAiCompat));
    std::cout<<"Settings control protocol validation PASS\n";
}
