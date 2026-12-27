#ifdef _WIN32
#include "formal_settings_model.hpp"
#include "windows_settings_control_client.hpp"
#include <chrono>
#include <iostream>
#include <cstdlib>
#define REQUIRE(x) do {if(!(x)){std::cerr<<"failed line "<<__LINE__<<"\n";std::exit(1);}}while(0)
using namespace hagemi::settings_ui::formal;
using namespace hagemi::app_settings;
int wmain(int argc,wchar_t** argv) {
    REQUIRE(argc==2);
    std::filesystem::path root;
    for(unsigned i=0;i<32;++i) {
        auto path=std::filesystem::temp_directory_path()/(L"hagemi-ui-control 测试 "+
            std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count())+
            L"_"+std::to_wstring(i));
        std::error_code e;
        if(std::filesystem::create_directory(path,e)){root=path;break;}
    }
    REQUIRE(!root.empty());
    struct Cleanup {std::filesystem::path p;~Cleanup(){std::error_code e;std::filesystem::remove_all(p,e);}} cleanup{root};
    auto client=std::make_shared<WindowsSettingsControlClient>(std::filesystem::absolute(argv[1]),root);
    REQUIRE(!client->instance().empty());
    const auto initial_instance=client->instance();
    REQUIRE(client->credential_status(static_cast<ProviderChoice>(-1))==CredentialStatus::Unavailable);
    REQUIRE(client->instance()==initial_instance);
    REQUIRE(client->credential_status(ProviderChoice::MockLocal)==CredentialStatus::NotRequired);
    FormalSettingsModel model(root,client);
    model.reset_worker_connection(client->instance());
    REQUIRE(!model.load_from_disk().ok());
    REQUIRE(model.current_credential_status()==CredentialStatus::NotRequired);
    model.set_draft_ai_features_enabled(true);
    model.set_draft_provider(ProviderChoice::OpenAiCompat);
    model.set_draft_model_id("fixture-openai");
    REQUIRE(model.current_credential_status()==CredentialStatus::NotConfigured);
    auto first=model.save_and_apply();REQUIRE(first.state==SaveOutcomeState::AppliedConfirmed&&first.active_generation==2);
    REQUIRE(model.applied_known()&&model.applied().ai_features_enabled);
    model.set_draft_ai_features_enabled(false);
    auto second=model.save_and_apply();REQUIRE(second.state==SaveOutcomeState::AppliedConfirmed&&second.active_generation==3);
    REQUIRE(model.applied_known()&&!model.applied().ai_features_enabled);
    auto reread=AppSettingsStore(root, root/"settings.cfg").load();
    REQUIRE(reread.ok()&&reread.settings==model.persisted());
    std::cout<<"Windows real private child settings interface plus model save/readback PASS\n";
}
#endif
