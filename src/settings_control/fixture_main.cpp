// Test-only persistent private-stdio settings control service.
// Real credential stores and network libraries are deliberately not linked.
#include "settings_control.hpp"
#include "config_store/in_memory_config_store.hpp"
#include <algorithm>
#include <charconv>
#include <iostream>
#include <random>
#include <sstream>
#include <string_view>
#include <stdexcept>

namespace {
using namespace hagemi::settings_control;
std::string hex_string(const std::string& s) {
    constexpr char hex[]="0123456789abcdef";std::string out;out.reserve(s.size()*2);
    for(unsigned char c:s){out+=hex[c>>4];out+=hex[c&15];}return out;
}
bool parse_sequence(const std::string& s,std::uint64_t& v) {
    if(s.empty()||s.size()>20||!std::all_of(s.begin(),s.end(),[](char c){return c>='0'&&c<='9';})) return false;
    const auto p=std::from_chars(s.data(),s.data()+s.size(),v);
    return p.ec==std::errc{}&&p.ptr==s.data()+s.size()&&v!=0;
}
std::string instance_token() {
    std::random_device random;
    std::string octets(16,'\0');
    for(char& c:octets)c=static_cast<char>(random()&0xff);
    return hex_string(octets);
}
class FixtureCredentialStatus final: public cs::IConfigStatusQuery {
public:
    explicit FixtureCredentialStatus(bool seeded):seeded_(seeded) {
        if(seeded_) {
            auto sample=cs::SecretBuffer::from_string("synthetic-only-status-fixture");
            if(store_.write({"openai","api_key"},sample).status!=cs::StoreStatus::Ok) 
                throw std::runtime_error("fixture initialization failed");
        }
    }
    cs::ConfigStatusResult query_status(const cs::ConfigKey& key) const override {
        
        // These are synthetic presence states, no actual OS calls.
        if(seeded_&&key.service=="gemini"&&key.name=="api_key")return {cs::StoreStatus::BackendError,false,0};
        return store_.query_status(key);
    }
private:
    bool seeded_;
    cs::InMemoryConfigStore store_;
};
void print_snapshot(std::uint64_t seq,const std::string& instance,const Snapshot& snap) {
    std::string encoded;
    if(!as::encode_settings(snap.settings,encoded)) {std::cout<<"ERR\n"<<std::flush;return;}
    std::cout<<"SETTINGS "<<seq<<" "<<instance<<" "<<snap.generation<<" "
             <<(snap.ok?1:0)<<" "<<(snap.fallback?1:0)<<" "
             <<as::settings_status_name(snap.error)<<" "<<hex_string(encoded)<<"\n"<<std::flush;
}
}
int run_fixture(const std::filesystem::path& root,bool synthetic) {
    try {
        as::AppSettingsStore store(root,root/"settings.cfg");
        FixtureCredentialStatus credentials(synthetic);
        ControlSession service(store,credentials);
        const auto instance=instance_token();
        std::uint64_t last_seq=0;
        bool overflow=false;
        std::string line;
        for(char ch;std::cin.get(ch);) {
            if(ch!='\n') {
                if(line.size()<128)line+=ch;else overflow=true;
                continue;
            }
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            bool valid=!overflow;
            std::istringstream in(line);
            std::string verb,seq_text,arg,extra;
            std::uint64_t seq=0;
            if(!(in>>verb>>seq_text)||!parse_sequence(seq_text,seq)||seq<=last_seq)valid=false;
            if(valid&&(verb=="RELOAD"||verb=="SNAPSHOT")&&!(in>>extra)) {
                last_seq=seq;
                print_snapshot(seq,instance,verb=="RELOAD"?service.reload():service.snapshot());
            } else if(valid&&verb=="STATUS"&&(in>>arg)&&!(in>>extra)) {
                as::ProviderChoice provider;
                if(as::parse_provider(arg,provider)) {
                    last_seq=seq;
                    std::cout<<"STATUS "<<seq<<" "<<instance<<" "<<service.snapshot().generation<<" "
                             <<as::provider_to_string(provider)<<" "<<credential_state_name(service.credential_status(provider))
                             <<"\n"<<std::flush;
                }else std::cout<<"ERR\n"<<std::flush;
            }else std::cout<<"ERR\n"<<std::flush;
            overflow=false;line.clear();
        }
        return 0;
    } catch (...) {return 3;}
}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv) {
    if((argc!=3&&argc!=4)||std::wstring_view(argv[1])!=L"--settings-root"||
       (argc==4&&std::wstring_view(argv[3])!=L"--synthetic-status"))return 2;
    return run_fixture(std::filesystem::path(argv[2]),argc==4);
}
#else
int main(int argc,char** argv) {
    if((argc!=3&&argc!=4)||std::string_view(argv[1])!="--settings-root"||
       (argc==4&&std::string_view(argv[3])!="--synthetic-status"))return 2;
    return run_fixture(std::filesystem::path(argv[2]),argc==4);
}
#endif
