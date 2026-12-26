#pragma once

#include "app_settings/app_settings_store.hpp"
#include "config_store/config_store_types.hpp"
#include <limits>
#include <mutex>

namespace hagemi::settings_control {
namespace as = hagemi::app_settings;
namespace cs = hagemi::config_store;

enum class CredentialState { Configured, NotConfigured, NotRequired, StoreError };
inline const char* credential_state_name(CredentialState s) noexcept {
    switch (s) {
        case CredentialState::Configured: return "configured";
        case CredentialState::NotConfigured: return "not_configured";
        case CredentialState::NotRequired: return "not_required";
        default: return "store_error";
    }
}

struct Snapshot {
    std::uint64_t generation=0;
    bool ok=false;
    bool fallback=true;
    as::AppSettings settings{};
    as::SettingsStatus error=as::SettingsStatus::InternalError;
};

// This is an independent settings control process, not the existing per-input
// suggestion Worker. Its generation is local to its instance and does not
// imply cancellation inside another process. The parent must invalidate any
// UI display on process restart or failed connection.
class ControlSession {
public:
    explicit ControlSession(as::AppSettingsStore& store, const cs::IConfigStatusQuery& credentials)
        : store_(store), credentials_(credentials) { (void)reload(); }

    Snapshot reload() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation_==std::numeric_limits<std::uint64_t>::max()) {
            state_=Snapshot{};
            state_.generation=generation_;
            return state_;
        }
        const auto loaded=store_.load();
        ++generation_;
        state_={generation_,loaded.ok(),!loaded.ok(),loaded.ok()?loaded.settings:as::AppSettings::safe_defaults(),loaded.status};
        return state_;
    }

    Snapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    CredentialState credential_status(as::ProviderChoice provider) const noexcept {
        try {
            if (provider==as::ProviderChoice::MockLocal) return CredentialState::NotRequired;
            cs::ConfigKey key;
            if (provider==as::ProviderChoice::OpenAiCompat) key={"openai","api_key"};
            else if (provider==as::ProviderChoice::GeminiApi) key={"gemini","api_key"};
            else return CredentialState::StoreError;
            const auto status=credentials_.query_status(key);
            if (status.status!=cs::StoreStatus::Ok) return CredentialState::StoreError;
            return status.configured?CredentialState::Configured:CredentialState::NotConfigured;
        } catch (...) { return CredentialState::StoreError; }
    }

private:
    as::AppSettingsStore& store_;
    const cs::IConfigStatusQuery& credentials_;
    mutable std::mutex mutex_;
    std::uint64_t generation_=0;
    Snapshot state_{};
};
} // namespace hagemi::settings_control
