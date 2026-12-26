#pragma once

#include "app_settings_types.hpp"

#include <cstdint>
#include <string>

namespace hagemi::settings_ui::formal {

enum class CredentialStatus {
    Configured = 0,
    NotConfigured = 1,
    NotRequired = 2,
    StoreError = 3,
    Unavailable = 4,
};

inline bool is_valid_credential_status(CredentialStatus s) noexcept {
    switch (s) {
        case CredentialStatus::Configured:
        case CredentialStatus::NotConfigured:
        case CredentialStatus::NotRequired:
        case CredentialStatus::StoreError:
        case CredentialStatus::Unavailable:
            return true;
    }
    return false;
}

inline CredentialStatus sanitize_credential_status(CredentialStatus s) noexcept {
    return is_valid_credential_status(s) ? s : CredentialStatus::Unavailable;
}

inline const char* credential_status_name(CredentialStatus s) noexcept {
    switch (s) {
        case CredentialStatus::Configured: return "configured";
        case CredentialStatus::NotConfigured: return "not_configured";
        case CredentialStatus::NotRequired: return "not_required";
        case CredentialStatus::StoreError: return "store_error";
        case CredentialStatus::Unavailable: return "unavailable";
    }
    return "unavailable";
}

inline const char* credential_status_label_zh(CredentialStatus s) noexcept {
    switch (s) {
        case CredentialStatus::Configured: return "凭据状态：已配置（仅由后台确认）";
        case CredentialStatus::NotConfigured: return "凭据状态：未配置";
        case CredentialStatus::NotRequired: return "凭据状态：无需凭据（本地模式）";
        case CredentialStatus::StoreError: return "凭据状态：凭据存储异常";
        case CredentialStatus::Unavailable: return "凭据状态：不可用（后台未连接）";
    }
    return "凭据状态：不可用（后台未连接）";
}

enum class ControlStatusCode {
    Ok = 0,
    Unavailable = 1,
    InvalidResponse = 2,
    StaleGeneration = 3,
    StaleInstance = 4,
    FallbackActive = 5,
    ApplyFailed = 6,
};

inline bool is_valid_control_status_code(ControlStatusCode c) noexcept {
    switch (c) {
        case ControlStatusCode::Ok:
        case ControlStatusCode::Unavailable:
        case ControlStatusCode::InvalidResponse:
        case ControlStatusCode::StaleGeneration:
        case ControlStatusCode::StaleInstance:
        case ControlStatusCode::FallbackActive:
        case ControlStatusCode::ApplyFailed:
            return true;
    }
    return false;
}

inline const char* control_status_name(ControlStatusCode c) noexcept {
    switch (c) {
        case ControlStatusCode::Ok: return "ok";
        case ControlStatusCode::Unavailable: return "unavailable";
        case ControlStatusCode::InvalidResponse: return "invalid_response";
        case ControlStatusCode::StaleGeneration: return "stale_generation";
        case ControlStatusCode::StaleInstance: return "stale_instance";
        case ControlStatusCode::FallbackActive: return "fallback_active";
        case ControlStatusCode::ApplyFailed: return "apply_failed";
    }
    return "invalid_response";
}

// Returned by ISettingsControlClient::reload().
// Contains fixed status codes only; MUST NEVER echo raw user input or secrets.
struct ReloadResponse {
    bool ok = false;
    std::uint64_t active_generation = 0U;
    std::string worker_instance;
    hagemi::app_settings::AppSettings effective_settings =
        hagemi::app_settings::AppSettings::safe_defaults();
    bool fallback = false;
    ControlStatusCode status_code = ControlStatusCode::Unavailable;
};

// Read-only control interface for Worker reload and credential status queries.
// Deliberately exposes NO credential read/write/save APIs and NO password handling.
class ISettingsControlClient {
public:
    virtual ~ISettingsControlClient() = default;

    virtual ReloadResponse reload() = 0;

    virtual CredentialStatus credential_status(
        hagemi::app_settings::ProviderChoice provider) const = 0;
};

// Default offline client injected when no Worker IPC is wired.
// Never fakes "configured" or "applied".
class UnavailableSettingsControlClient final : public ISettingsControlClient {
public:
    ReloadResponse reload() override {
        ReloadResponse r;
        r.ok = false;
        r.active_generation = 0U;
        r.worker_instance.clear();
        r.effective_settings = hagemi::app_settings::AppSettings::safe_defaults();
        r.fallback = false;
        r.status_code = ControlStatusCode::Unavailable;
        return r;
    }

    CredentialStatus credential_status(
        hagemi::app_settings::ProviderChoice /*provider*/) const override {
        return CredentialStatus::Unavailable;
    }
};

}  // namespace hagemi::settings_ui::formal