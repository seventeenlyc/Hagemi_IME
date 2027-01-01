#pragma once

#include "ai_worker/provider_worker_config.hpp"
#include "app_settings/app_settings_store.hpp"
#include "provider_runtime/provider_runtime_coordinator.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace hagemi::ipc::product_association { class TimedFocusAuthority; }

namespace hagemi::ai {

enum class WorkerReloadStatus {
    Applied, Disabled, SettingsUnavailable, InvalidConfig, RuntimeRejected, InternalError
};

// Nonsecret, trusted in-process view. An authority stamp prevents stale
// requests; it is NOT IPC authentication and must never substitute for it.
struct WorkerAuthorityView {
    bool enabled = false;
    provider_wire::ProviderKind provider = provider_wire::ProviderKind::Unspecified;
    std::string model_id;
    provider_runtime::RuntimeAuthorityStamp stamp;
};

// No provider/model, URL, credentials, focus assertion or surrounding text
// can be chosen in a suggestion message. Focus is a separate trusted action.
struct WorkerSuggestionRequest {
    provider_runtime::RuntimeAuthorityStamp stamp;
    std::uint64_t session_id = 0;
    std::uint64_t revision_id = 0;
    std::uint64_t request_seq = 0;
    std::string request_id;
    std::string pinyin;
};

// Persistent in-process authority for the future Worker/broker integration.
// The caller owns the stable, validated settings root and trusted IPC/focus
// boundary. This class owns the coordinator; it never exposes mutable config,
// and a constructed (but not explicitly reloaded) session is OFF.
class ProviderWorkerSession {
public:
    ProviderWorkerSession(const app_settings::AppSettingsStore& settings,
                          std::shared_ptr<config_store::IConfigStore> credential_store,
                          std::shared_ptr<provider_runtime::IWireCodec> codec,
                          std::shared_ptr<provider_http::IHttpTransport> transport,
                          provider_runtime::RuntimeLimits limits = {})
        : settings_(settings), limits_(limits), disabled_(make_disabled()),
          runtime_(std::move(credential_store), std::move(codec), std::move(transport), disabled_) {}

    // The borrowed settings store must outlive the session. Reject temporary
    // stores (including const rvalues) instead of binding a dangling reference.
    ProviderWorkerSession(const app_settings::AppSettingsStore&&,
                          std::shared_ptr<config_store::IConfigStore>,
                          std::shared_ptr<provider_runtime::IWireCodec>,
                          std::shared_ptr<provider_http::IHttpTransport>,
                          provider_runtime::RuntimeLimits = {}) = delete;
    ProviderWorkerSession(const ProviderWorkerSession&) = delete;
    ProviderWorkerSession& operator=(const ProviderWorkerSession&) = delete;

    // Revoke before any filesystem access. Never hold this wrapper mutex
    // during provider execution. If the disk is unreadable or validation
    // fails, the old provider/model cannot continue or display a candidate.
    WorkerReloadStatus reload() {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        try {
            if (!runtime_.update_config(disabled_)) return WorkerReloadStatus::RuntimeRejected;
            const auto loaded = settings_.load();
            if (!loaded.ok()) return WorkerReloadStatus::SettingsUnavailable;
            return apply_settings_locked(loaded.settings);
        } catch (...) {
            // Revocation above already cancelled old calls. Even if config
            // construction/publish throws, block the wrapper and revoke the
            // coordinator again so a partially-published profile cannot run.
            try { (void)runtime_.update_config(disabled_); } catch (...) {}
            return WorkerReloadStatus::InternalError;
        }
    }

    // Revoke is a runtime operation, not a disk write. A later trusted reload
    // of enabled settings may publish a fresh bound generation.
    bool revoke() {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        try { return runtime_.update_config(disabled_); } catch (...) { return false; }
    }

    bool update_host_context(const provider_runtime::HostContextSnapshot& context) {
        std::lock_guard<std::mutex> lock(mutex_);
        return runtime_.update_host_context(context);
    }

    void invalidate_host_context() {
        std::lock_guard<std::mutex> lock(mutex_);
        runtime_.invalidate_host_context();
    }

    WorkerAuthorityView current_view() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) return {};
        return {true, selected_provider(), profile_.bound_model_id, runtime_.current_authority_stamp()};
    }

    provider_runtime::RuntimeResult execute(const WorkerSuggestionRequest& request,
                                             const provider_http::CancelToken& cancel) {
        namespace pr = provider_runtime;
        try {
            pr::RuntimeRequest bound;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!active_) return failure(request, pr::RuntimeError::DisabledByDefault);
                if (!request.stamp.complete()) return failure(request, pr::RuntimeError::InvalidRequest);
                const auto stamp = runtime_.current_authority_stamp();
                if (request.stamp.instance_id != stamp.instance_id ||
                    request.stamp.context_generation != stamp.context_generation)
                    return failure(request, pr::RuntimeError::StaleResultDropped);
                if (request.stamp.config_generation != stamp.config_generation)
                    return failure(request, pr::RuntimeError::ConfigChangedDropped);
                // Reject oversize/invalid input before copying into the runtime.
                if (!provider_wire::is_valid_ascii_pinyin(request.pinyin) ||
                    !provider_wire::is_valid_identifier(request.request_id, provider_wire::WireLimits::kMaxRequestIdLen) ||
                    request.session_id == 0 || request.revision_id == 0 || request.request_seq == 0)
                    return failure(request, pr::RuntimeError::InvalidRequest);
                bound.session_id = request.session_id;
                bound.revision_id = request.revision_id;
                bound.request_seq = request.request_seq;
                bound.request_id = request.request_id;
                bound.pinyin = request.pinyin;
                bound.provider = selected_provider();
                bound.model_id = profile_.bound_model_id;
                bound.authority = request.stamp;
            }
            // A reload, revoke or focus change between unlocking and admission
            // invalidates bound.authority. The coordinator checks it atomically
            // and propagates cancellation to any already-admitted transport.
            auto result = runtime_.execute(bound, cancel);
            if (result.ok && !result.candidates.empty() &&
                !can_display_result(result, pr::detail::steady_now_ms())) {
                result.set_error(pr::RuntimeError::StaleResultDropped);
            }
            return result;
        } catch (...) {
            return failure(request, pr::RuntimeError::InternalException);
        }
    }

    provider_runtime::RuntimeResult execute(const WorkerSuggestionRequest& request) {
        provider_http::CancelToken cancel;
        return execute(request, cancel);
    }

    bool can_display_result(const provider_runtime::RuntimeResult& result, std::uint64_t now_ms) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_ && runtime_.can_display_result(result, now_ms);
    }

private:
    friend class hagemi::ipc::product_association::TimedFocusAuthority;
    // Only the trusted in-process timed owner can publish an already-read
    // nonsecret snapshot. No wire command or public setter accepts it.
    WorkerReloadStatus publish_shared(const app_settings::AppSettings& settings) {
        std::lock_guard<std::mutex> lock(mutex_);
        active_=false;
        try {
            if(!runtime_.update_config(disabled_))return WorkerReloadStatus::RuntimeRejected;
            return apply_settings_locked(settings);
        }catch(...){
            try{(void)runtime_.update_config(disabled_);}catch(...){}
            return WorkerReloadStatus::InternalError;
        }
    }
    WorkerReloadStatus apply_settings_locked(const app_settings::AppSettings& settings){
        if(app_settings::validate_settings(settings)!=app_settings::SettingsStatus::Ok)
            return WorkerReloadStatus::InvalidConfig;
        if(!settings.effective_cloud_calls())return WorkerReloadStatus::Disabled;
        auto config=make_bound_worker_config(settings,limits_);
        if(!config.enabled)return WorkerReloadStatus::InvalidConfig;
        if(!runtime_.update_config(config))return WorkerReloadStatus::RuntimeRejected;
        profile_=std::move(config);
        active_=true;
        return WorkerReloadStatus::Applied;
    }

    static provider_runtime::RuntimeConfig make_disabled() {
        provider_runtime::RuntimeConfig disabled;
        disabled.require_authority_binding = true;
        return disabled;
    }

    provider_wire::ProviderKind selected_provider() const noexcept {
        return profile_.gemini_enabled ? provider_wire::ProviderKind::Gemini
                                       : provider_wire::ProviderKind::OpenAiCompatible;
    }

    static provider_runtime::RuntimeResult failure(const WorkerSuggestionRequest& request,
                                                   provider_runtime::RuntimeError error) {
        provider_runtime::RuntimeResult result;
        result.session_id = request.session_id;
        result.revision_id = request.revision_id;
        result.request_seq = request.request_seq;
        result.set_error(error);
        return result;
    }

    const app_settings::AppSettingsStore& settings_;
    const provider_runtime::RuntimeLimits limits_;
    const provider_runtime::RuntimeConfig disabled_;
    mutable std::mutex mutex_;
    bool active_ = false;
    provider_runtime::RuntimeConfig profile_;
    provider_runtime::ProviderRuntimeCoordinator runtime_;
};

}  // namespace hagemi::ai
