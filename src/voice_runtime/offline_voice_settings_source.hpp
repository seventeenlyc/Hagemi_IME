#pragma once

#include "../voice_session/voice_session_model.hpp"
#include "../settings_control/settings_control.hpp"

#include <limits>
#include <mutex>
#include <optional>

namespace hagemi::ai_backend { class OfflineAgentVoiceOwner; }

namespace hagemi::voice_runtime {

// Trusted in-process OFFLINE fixture only. A caller supplies a private isolated
// AppSettingsStore and clock; neither system paths nor credential stores are
// discovered. This owner is the sole publisher for its own model. Borrowers
// must finish before its destruction; never publish directly through the model.
class OfflineVoiceSettingsSource final {
    using Status = voice_session::VoiceStatus;
    // All authoritative samples (including model checks) use one serialized
    // monotonic high-water mark. A rollback/zero permanently fails this owner.
    class CheckedClock final : public voice_session::IClock {
    public:
        explicit CheckedClock(const voice_session::IClock& clock) : clock_(clock) {}
        std::uint64_t now_ms() const noexcept override {
            std::lock_guard<std::mutex> lock(mutex_);
            if (failed_) return 0;
            const auto now = clock_.now_ms();
            if (!now || now < last_) { failed_=true; return 0; }
            last_=now;
            return now;
        }
    private:
        const voice_session::IClock& clock_;
        mutable std::mutex mutex_;
        mutable bool failed_=false;
        mutable std::uint64_t last_=0;
    };
    class NoCredentials final : public config_store::IConfigStatusQuery {
    public:
        config_store::ConfigStatusResult query_status(const config_store::ConfigKey&) const override {
            return {config_store::StoreStatus::Unsupported,false,0};
        }
    };
public:
    OfflineVoiceSettingsSource(const voice_session::IClock& clock,
                               app_settings::AppSettingsStore& isolated_store)
        : clock_(clock), store_(isolated_store),
          model_(clock_,voice_session::VoiceAuthorityMode::SettingsBoundOfflineFixture) {}
    OfflineVoiceSettingsSource(const voice_session::IClock&&, app_settings::AppSettingsStore&)=delete;
    OfflineVoiceSettingsSource(const OfflineVoiceSettingsSource&)=delete;
    OfflineVoiceSettingsSource& operator=(const OfflineVoiceSettingsSource&)=delete;

    voice_session::VoiceSessionModel& model() noexcept { return model_; }
    const voice_session::VoiceSessionModel& model() const noexcept { return model_; }
    const voice_session::IClock& clock() const noexcept { return clock_; }

    // Revocation precedes disk I/O, including failure and explicit reload of
    // identical bytes. The deadline starts before the read, never after it.
    Status reload(std::uint64_t ttl_ms) {
        std::lock_guard<std::mutex> lock(mutex_);
        model_.revoke_settings();
        const auto start=clock_.now_ms();
        if (!start) return Status::ClockRollback;
        if (!ttl_ms || ttl_ms>voice_session::kVoiceSettingsMaxTtlMs ||
            ttl_ms>std::numeric_limits<std::uint64_t>::max()-start)
            return Status::InvalidInput;
        try {
            settings_control::Snapshot snapshot;
            if (!control_) {
                // ControlSession's constructor performs its first real load.
                control_.emplace(store_,credentials_);
                snapshot=control_->snapshot();
            } else {
                snapshot=control_->reload();
            }
            return publish_locked(snapshot,start+ttl_ms);
        } catch (...) {
            model_.revoke_settings();
            return Status::InvalidInput;
        }
    }

    void revoke() {
        std::lock_guard<std::mutex> lock(mutex_);
        model_.revoke_settings();
    }

private:
    friend class hagemi::ai_backend::OfflineAgentVoiceOwner;
    Status publish_shared(const settings_control::Snapshot& snapshot,std::uint64_t deadline){
        std::lock_guard<std::mutex> lock(mutex_);
        model_.revoke_settings();
        try{return publish_locked(snapshot,deadline);}
        catch(...){model_.revoke_settings();return Status::InvalidInput;}
    }
    Status publish_locked(const settings_control::Snapshot& snapshot,std::uint64_t deadline){
        if(!clock_.now_ms())return Status::ClockRollback;
        voice_session::VoiceSettingsPublication publication;
        publication.source_instance=model_.instance_id();
        publication.generation=snapshot.generation;
        publication.expires_at_ms=deadline;
        publication.load_ok=snapshot.ok&&!snapshot.fallback&&snapshot.error==app_settings::SettingsStatus::Ok;
        publication.settings=snapshot.settings;
        return model_.publish_settings(publication);
    }

    CheckedClock clock_;
    app_settings::AppSettingsStore& store_;
    NoCredentials credentials_;
    std::optional<settings_control::ControlSession> control_;
    voice_session::VoiceSessionModel model_;
    std::mutex mutex_;
};

} // namespace hagemi::voice_runtime
