#include "ipc/product_worker/windows_product_backend.hpp"
#include "ipc/product_worker/windows_settings_intent.hpp"
#include <fstream>
#include <algorithm>
#include <cstddef>
#include <winioctl.h>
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
    bool moved_root=false,moved_parent=false,own_junction=false;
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
    fs::path root_move() const {return root.parent_path()/L"settings-held-rename-probe";}
    fs::path parent_move() const {return root.parent_path().parent_path()/L"HagemiIME-intent-rename-probe";}
    bool restore_paths() {
        if(own_junction){
            // Remove only the owned directory junction itself, never its target.
            if(!RemoveDirectoryW(root.parent_path().c_str()))return false;
            own_junction=false;
        }
        if(moved_parent){
            if(!MoveFileExW(parent_move().c_str(),root.parent_path().c_str(),0))return false;
            moved_parent=false;
        }
        if(moved_root){
            if(!MoveFileExW(root_move().c_str(),root.c_str(),0))return false;
            moved_root=false;
        }
        return true;
    }
    bool cleanup() {
        if(!restore_paths())return false;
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
// Test-only direct mount-point reparse buffer over two owned disposable
// paths; no symlink privilege or external command is required.
bool make_fixture_junction(OwnedSettingsFixture& fixture){
    const auto alias=fixture.root.parent_path(), target=fixture.parent_move();
    if(!fixture.moved_parent||!CreateDirectoryW(alias.c_str(),nullptr))return false;
    fixture.own_junction=true;
    detail::Handle h(CreateFileW(alias.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!h.valid())return false;
    struct MountPoint {
        DWORD tag=IO_REPARSE_TAG_MOUNT_POINT;
        WORD length=0,reserved=0,sub_offset=0,sub_length=0,print_offset=0,print_length=0;
        wchar_t names[4096]{};
    } data;
    static_assert(offsetof(MountPoint,names)==16,"mount-point reparse layout");
    const std::wstring print=target.wstring(), substitute=L"\\??\\"+print;
    if(substitute.size()+print.size()+2>std::size(data.names))return false;
    data.sub_length=static_cast<WORD>(substitute.size()*sizeof(wchar_t));
    data.print_offset=static_cast<WORD>(data.sub_length+sizeof(wchar_t));
    data.print_length=static_cast<WORD>(print.size()*sizeof(wchar_t));
    data.length=static_cast<WORD>(8+data.print_offset+data.print_length+sizeof(wchar_t));
    std::copy(substitute.begin(),substitute.end(),data.names);
    std::copy(print.begin(),print.end(),data.names+substitute.size()+1);
    DWORD returned=0;
    return DeviceIoControl(h.value,FSCTL_SET_REPARSE_POINT,&data,
        static_cast<DWORD>(8+data.length),nullptr,0,&returned,nullptr)!=FALSE;
}
bool test_settings_directory_hold(OwnedSettingsFixture& fixture,ProductWorkerConnection& connection,
                                  const std::string& expected){
    // Two independently tested rename targets, root and its ancestor.
    // Exclusive ownership of both destination names is required first.
    if(fs::exists(fixture.root_move())||fs::exists(fixture.parent_move()))return false;
    auto held=SettingsIntentDirectory::open();
    if(!held)return false;
    fixture.moved_root=MoveFileExW(fixture.root.c_str(),fixture.root_move().c_str(),0)!=FALSE;
    if(fixture.moved_root){held.reset();return false;}
    fixture.moved_parent=MoveFileExW(fixture.root.parent_path().c_str(),fixture.parent_move().c_str(),0)!=FALSE;
    if(fixture.moved_parent){held.reset();return false;}
    held.reset();
    fixture.moved_root=MoveFileExW(fixture.root.c_str(),fixture.root_move().c_str(),0)!=FALSE;
    if(!fixture.moved_root||!fixture.restore_paths())return false;
    fixture.moved_parent=MoveFileExW(fixture.root.parent_path().c_str(),fixture.parent_move().c_str(),0)!=FALSE;
    if(!fixture.moved_parent||!make_fixture_junction(fixture))return false;
    const auto attrs=GetFileAttributesW(fixture.root.parent_path().c_str());
    if(attrs==INVALID_FILE_ATTRIBUTES||!(attrs&FILE_ATTRIBUTE_REPARSE_POINT)||
       fixture_bytes(fixture.file())!=expected||expected.empty()||
       SettingsIntentDirectory::open()||connection.settings_intent()!=SettingsIntent::Unavailable||
       !connection.status_off())return false;
    return fixture.restore_paths()&&connection.settings_intent()==SettingsIntent::Requested;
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
    // Confirm actual no-delete-share semantics and reject a reparse ancestor
    // even when its target contains valid requested settings.
    if(!test_settings_directory_hold(fixture,connection,before)||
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
bool test_backend_intent() {
    OwnedSettingsFixture fixture;
    ProductWorkerBackend backend;
    auto wait_for=[&](auto predicate,std::chrono::milliseconds budget){
        const auto deadline=std::chrono::steady_clock::now()+budget;
        while(!predicate()&&backend.state()!=BackendState::Faulted&&
              std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return predicate();
    };
    auto wait_intent=[&](std::uint64_t ticket,SettingsIntent expected){
        return ticket&&wait_for([&]{return backend.intent_observation(ticket)==expected;},
                                std::chrono::seconds(6));
    };
    if(!wait_for([&]{return backend.state()==BackendState::LastOffProof;},std::chrono::seconds(10))||
       backend.intent_observation(1))return false; // no automatic query
    const auto missing=backend.request_intent_refresh();
    if(!wait_intent(missing,SettingsIntent::Unavailable))return false;
    if(!fixture.create())return false;
    as::AppSettingsStore settings(fixture.root,fixture.file());
    as::AppSettings config;
    fixture.own_file=true;
    if(!settings.save(config).ok())return false;
    const auto disabled=backend.request_intent_refresh();
    if(disabled<=missing||backend.intent_observation(missing)||
       !wait_intent(disabled,SettingsIntent::Disabled))return false;
    config.ai_features_enabled=true;
    if(!settings.save(config).ok())return false;
    const auto before=fixture_bytes(fixture.file());
    // Last observed intent is not the current config or a subscription.
    const auto last=backend.intent_observation(disabled);
    if(last&&*last!=SettingsIntent::Disabled)return false;
    const auto superseded=backend.request_intent_refresh();
    const auto requested=backend.request_intent_refresh();
    if(superseded<=disabled||requested<=superseded||backend.intent_observation(disabled)||
       backend.intent_observation(superseded)||!wait_intent(requested,SettingsIntent::Requested)||
       before.empty()||before!=fixture_bytes(fixture.file()))return false;
    const auto initial=backend.off_proofs();
    if(!wait_for([&]{return !backend.intent_observation(requested);},std::chrono::seconds(5))||
       backend.state()!=BackendState::LastOffProof||backend.off_proofs()<=initial)return false;
    // Heartbeats must not renew an expired intent.
    std::this_thread::sleep_for(std::chrono::milliseconds(650));
    if(backend.intent_observation(requested))return false;
    const auto fresh=backend.request_intent_refresh();
    if(!wait_intent(fresh,SettingsIntent::Requested))return false;
    const auto revoke=backend.request_revoke();
    if(!revoke||backend.intent_observation(fresh)||
       !wait_for([&]{return backend.acknowledged_revoke()>=revoke;},std::chrono::seconds(4)))return false;
    const auto again=backend.request_intent_refresh();
    if(!wait_intent(again,SettingsIntent::Requested)||before!=fixture_bytes(fixture.file()))return false;
    backend.request_shutdown();
    if(backend.intent_observation(again)||backend.request_intent_refresh()!=0||
       !wait_for([&]{return backend.state()==BackendState::Stopped;},std::chrono::seconds(6)))return false;
    return fixture.cleanup();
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
           rejected.off_proofs()!=0 || rejected.request_revoke()!=0 ||
           rejected.request_intent_refresh()!=0 || rejected.intent_observation(1)) return 14;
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
    std::cout<<"Actual protected Worker read-only settings intent missing/disabled/requested/hardlink/malformed, held rename and ancestor junction, OFF invariants PASS\\n";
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
    if(!test_backend_intent())return 19;
    std::cout<<"Actual protected backend explicit intent refresh, supersession, expiry, revoke and shutdown PASS\\n";
    std::cout<<"Protected Worker backend held beyond idle timeout, queued revoke ACK and clean shutdown PASS\n";
    return 0;
}
