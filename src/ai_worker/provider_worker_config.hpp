#pragma once

#include "app_settings/app_settings_types.hpp"
#include "provider_runtime/provider_runtime_types.hpp"

namespace hagemi::ai {

// Internal trusted settings-to-runtime adapter. It grants no network or
// credential access itself. A separate live backend and consent gate is still
// required; currently used by the offline real-wire Worker fixture.
inline provider_runtime::RuntimeConfig make_bound_worker_config(
    const app_settings::AppSettings& settings,
    const provider_runtime::RuntimeLimits& limits = {}) {
    namespace pr = provider_runtime;
    namespace as = app_settings;
    pr::RuntimeConfig config;
    config.require_authority_binding = true;
    config.limits = limits;
    if (as::validate_settings(settings) != as::SettingsStatus::Ok ||
        !settings.effective_cloud_calls()) return config;
    if (settings.provider == as::ProviderChoice::GeminiApi) {
        if (!pr::normalize_gemini_model_id(settings.model_id, config.bound_model_id)) return config;
        config.gemini_enabled = true;
    } else if (settings.provider == as::ProviderChoice::OpenAiCompat) {
        config.bound_model_id = settings.model_id;
        config.openai_enabled = true;
    } else {
        return config;
    }
    config.enabled = true;
    if (!pr::validate_runtime_config(config)) {
        // Do not carry a partially accepted model or selected provider.
        pr::RuntimeConfig disabled;
        disabled.require_authority_binding = true;
        return disabled;
    }
    return config;
}

}  // namespace hagemi::ai
