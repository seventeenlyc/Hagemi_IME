#pragma once
// Compiled into the native TSF bridge only in the hosted fixture build.
// No actual provider, platform credential store, user settings or document text.
#include "timed_association_host.hpp"
#include "ai_worker/provider_runtime_fixture.hpp"
#include <stdexcept>

namespace hagemi::ipc::product_association {
class NativeSyntheticSession final {
public:
    NativeSyntheticSession(const std::filesystem::path& unique_root,
                           const IFocusClock& clock,
                           std::shared_ptr<ph::IHttpTransport> transport=std::make_shared<ai::fixture::FixtureTransport>())
        : settings_(unique_root,unique_root/"settings.cfg"),
          credentials_(std::make_shared<config_store::InMemoryConfigStore>()),
          worker_(settings_,credentials_,
                  std::make_shared<ai::fixture::RealWire>(),
                  std::move(transport),limits()),
          clock_(clock) {
        // The caller owns a newly created isolated directory. Never read or
        // overwrite an existing settings document, even in the fixture.
        if(std::filesystem::exists(unique_root/"settings.cfg"))
            throw std::runtime_error("fixture settings collision");
        config_store::SecretBuffer secret;
        if(!config_store::SecretBuffer::try_from_string(ai::fixture::kOpenAiFixtureKey,secret) ||
           credentials_->write({"openai","api_key"},secret).status!=config_store::StoreStatus::Ok)
            throw std::runtime_error("fixture credential initialization failed");
        secret.clear();
        app_settings::AppSettings synthetic;
        synthetic.ai_features_enabled=true;
        synthetic.cloud_calls_enabled=true; // synthetic coordinator gate, no live transport
        synthetic.provider=app_settings::ProviderChoice::OpenAiCompat;
        synthetic.model_id="fixture-openai";
        if(!settings_.save(synthetic).ok() || worker_.reload()!=ai::WorkerReloadStatus::Applied)
            throw std::runtime_error("fixture settings initialization failed");
        host_=std::make_unique<TimedAssociationHost>(worker_,clock_,true);
    }
    NativeSyntheticSession(const NativeSyntheticSession&)=delete;
    NativeSyntheticSession& operator=(const NativeSyntheticSession&)=delete;

    // The actual TSF adapter establishes the three synthetic-host facts
    // under its current edit lock. These booleans are never accepted from
    // input or the Worker. Invalid observations revoke the prior grant.
    bool observe(bool authorized,std::uint64_t focus,std::uint64_t revision) {
        if(!authorized||!focus||!revision||sequence_==UINT64_MAX){cancel();return false;}
        return host_->observe({++sequence_,clock_.now_ms(),focus,focus,revision,
            DesktopState::NormalUnlocked,FieldState::OrdinaryText,
            PrivacyState::NormalWindow,true})==FocusDecision::Authorized;
    }
    bool submit(std::string_view text) {
        display_.reset();
        // Only the two synthetic keystrokes exercised by the owned host.
        // Other input is never delivered even to the fake provider.
        if(text!="n"&&text!="ni"){cancel();return false;}
        return host_->submit(text,500);
    }
    bool poll(std::vector<std::string>& candidates,std::uint64_t& deadline) {
        display_=host_->poll(candidates,&deadline);
        return display_.has_value();
    }
    bool consume(std::size_t index,const std::string& expected,std::string& out) {
        ph::wipe_string(out);
        if(!display_){cancel();return false;}
        const auto ticket=host_->select(*display_,index,true);
        display_.reset();
        if(!ticket||!host_->consume(*ticket,out)||out!=expected){
            ph::wipe_string(out);cancel();return false;
        }
        return true;
    }
    void cancel() {
        display_.reset();
        if(sequence_!=UINT64_MAX)++sequence_;
        host_->invalidate(sequence_);
    }
private:
    static pr::RuntimeLimits limits(){
        pr::RuntimeLimits result;
        result.candidate_ttl_ms=500;
        result.timeout_ms=300;
        return result;
    }
    app_settings::AppSettingsStore settings_;
    std::shared_ptr<config_store::InMemoryConfigStore> credentials_;
    ai::ProviderWorkerSession worker_;
    const IFocusClock& clock_;
    std::unique_ptr<TimedAssociationHost> host_;
    std::optional<HostSelectionLease::DisplayTicket> display_;
    std::uint64_t sequence_=0;
};
}
