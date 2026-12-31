#include "ipc/product_worker/windows_product_backend.hpp"
#include "ipc/product_worker/windows_settings_intent.hpp"
#include <fstream>
#include <iterator>
#include <chrono>
#include <thread>
#include <iostream>
#include <string_view>
using namespace hagemi::ipc::product_worker;
namespace {
namespace as=hagemi::app_settings;
struct OwnedSettingsFixture {
    fs::path root;
    bool own_parent=false,own_root=false,own_file=false,own_link=false;
    bool create() {
        const auto fixed=settings_intent_root();
        if(!fixed) return false;
        root=*fixed;
        std::error_code ec;
        own_parent=fs::create_directory(root.parent_path(),ec);
        if(!own_parent||ec) return false; // reject any existing profile
        own_root=fs::create_directory(root,ec);
        return own_root&&!ec;
    }
    fs::path file() const {return root/L"settings.cfg";}
    fs::path link() const {return root/L"settings-link-check.cfg";}
    bool cleanup() {
        std::error_code ec;
        if(own_link){if(!fs::remove(link(),ec)||ec)return false;own_link=false;}
        if(own_file){fs::remove(file(),ec);if(ec)return false;own_file=false;}
        if(own_root){if(!fs::remove(root,ec)||ec)return false;own_root=false;}
        if(own_parent){if(!fs::remove(root.parent_path(),ec)||ec)return false;own_parent=false;}
        return true;
    }
    ~OwnedSettingsFixture(){try{(void)cleanup();}catch(...){}}
};
std::string fixture_bytes(const fs::path& file) {
    std::ifstream input(file,std::ios::binary);
    return {std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>()};
}
bool test_settings_intent(ProductWorkerConnection& connection) {
    if(connection.settings_intent()!=SettingsIntent::Unavailable||!connection.status_off())return false;
    OwnedSettingsFixture fixture;
    if(!fixture.create()||connection.settings_intent()!=SettingsIntent::Unavailable)return false;
    as::AppSettingsStore store(fixture.root,fixture.file());
    as::AppSettings settings;
    fixture.own_file=true; // only inside exclusively created fixture directory
    if(!store.save(settings).ok())return false;
    auto before=fixture_bytes(fixture.file());
    if(before.empty()||connection.settings_intent()!=SettingsIntent::Disabled||
       before!=fixture_bytes(fixture.file())||!connection.status_off())return false;
    settings.ai_features_enabled=true;
    if(!store.save(settings).ok())return false;
    before=fixture_bytes(fixture.file());
    if(before.empty()||connection.settings_intent()!=SettingsIntent::Requested||
       before!=fixture_bytes(fixture.file())||!connection.status_off())return false;
    // Revoke cannot turn on runtime or write the user's requested master bit.
    if(!connection.revoke()||connection.settings_intent()!=SettingsIntent::Requested||
       before!=fixture_bytes(fixture.file())||!connection.status_off())return false;
    // A second link to the same owned file is rejected; removing only
    // that fixture link restores the original ordinary file.
    fixture.own_link=CreateHardLinkW(fixture.link().c_str(),fixture.file().c_str(),nullptr)!=FALSE;
    if(!fixture.own_link||connection.settings_intent()!=SettingsIntent::Unavailable||
       !connection.status_off())return false;
    std::error_code ec;
    if(!fs::remove(fixture.link(),ec)||ec)return false;
    fixture.own_link=false;
    if(connection.settings_intent()!=SettingsIntent::Requested||before!=fixture_bytes(fixture.file()))return false;
    {std::ofstream bad(fixture.file(),std::ios::binary|std::ios::trunc);bad<<"invalid";if(!bad)return false;}
    if(connection.settings_intent()!=SettingsIntent::Unavailable||
       fixture_bytes(fixture.file())!="invalid"||!connection.status_off()||!fixture.cleanup())return false;
    return connection.settings_intent()==SettingsIntent::Unavailable&&connection.status_off();
}
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::string_view(argv[1]) == "--untrusted-location") {
        if (ProductImages::verify_current(ProductRole::Server) ||
            ProductWorkerConnection::launch()) return 3;
        ProductWorkerBackend rejected;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(rejected.state()==BackendState::Starting && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if(rejected.state()!=BackendState::Faulted || !rejected.launch_refused() ||
           rejected.off_proofs()!=0 || rejected.request_revoke()!=0) return 14;
        // Fault is terminal, not a retry; wait beyond a heartbeat interval.
        std::this_thread::sleep_for(std::chrono::milliseconds(650));
        if(rejected.state()!=BackendState::Faulted || rejected.off_proofs()!=0 ||
           rejected.acknowledged_revoke()!=0) return 15;
        return 0;
    }
    if (std::string_view(argv[1]) == "--abandon-child") {
        auto child=ProductWorkerConnection::launch();
        if (!child || !child->status_off()) return 8;
        // Fixture-only abrupt controller process exit; intentionally bypass
        // destructors. The child is owned by the creation-time job, and the
        // outer hosted launcher independently drains all descendants.
        ExitProcess(0);
    }
    if (std::string_view(argv[1]) != "--protected-test") return 2;
    // This test harness is copied to the fixed path only by the guarded
    // disposable runner script. It is not a production WeaselServer binary.
    if (!ProductImages::verify_current(ProductRole::Server)) return 4;
    auto connection = ProductWorkerConnection::launch();
    if(!connection||!test_settings_intent(*connection)) return 18;
    std::cout<<"Actual protected Worker read-only settings intent missing/disabled/requested/hardlink/malformed and OFF invariants PASS\\n";
    if (!connection->status_off() || !connection->revoke() ||
        !connection->status_off() || !connection->stop()) return 5;
    // A stopped channel must never be reused.
    if (connection->status_off()) return 6;
    auto next = ProductWorkerConnection::launch();
    if (!next || !next->status_off() || !next->stop()) return 7;
    // Real protected production Worker, held alive by backend heartbeat
    // longer than the native endpoint's five-second idle-read timeout.
    ProductWorkerBackend backend;
    auto wait_for=[&](auto predicate,std::chrono::milliseconds budget) {
        const auto deadline=std::chrono::steady_clock::now()+budget;
        while(!predicate() && backend.state()!=BackendState::Faulted &&
              std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return predicate();
    };
    if(!wait_for([&]{return backend.state()==BackendState::LastOffProof;},std::chrono::seconds(10))) return 9;
    const auto initial=backend.off_proofs();
    const auto began=std::chrono::steady_clock::now();
    if(!wait_for([&]{return std::chrono::steady_clock::now()-began>=std::chrono::milliseconds(5600) &&
        backend.off_proofs()>initial+2;},std::chrono::seconds(12))) return 10;
    const auto request=backend.request_revoke();
    if(!request||!wait_for([&]{return backend.acknowledged_revoke()>=request;},std::chrono::seconds(4))) return 11;
    const auto second=backend.request_revoke();
    const auto third=backend.request_revoke();
    if(second!=request+1 || third!=second+1) return 16;
    backend.request_shutdown();
    if(backend.request_revoke()!=0) return 13;
    if(!wait_for([&]{return backend.state()==BackendState::Stopped;},std::chrono::seconds(6))) return 12;
    if(backend.acknowledged_revoke()!=third || backend.request_revoke()!=0) return 17;
    std::cout<<"Protected Worker backend held beyond idle timeout, queued revoke ACK and clean shutdown PASS\n";
    return 0;
}
