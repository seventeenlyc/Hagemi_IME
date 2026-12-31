#pragma once

#include "provider_runtime_types.hpp"

#include "../config_store/config_store_types.hpp"
#include "../provider_http/provider_http_transport.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hagemi::provider_runtime {

namespace detail {

// Install before the first sensitive assignment, including pre-validation.
// A validation rejection or allocation/codec exception must erase both copies.
class WireInputWiper {
public:
    explicit WireInputWiper(provider_wire::WireRequestInput& input) noexcept : input_(input) {}
    WireInputWiper(const WireInputWiper&) = delete;
    WireInputWiper& operator=(const WireInputWiper&) = delete;
    ~WireInputWiper() noexcept { wipe(); }
    void wipe() noexcept {
        provider_http::wipe_string(input_.pinyin);
        provider_http::wipe_string(input_.minimal_context);
    }
private:
    provider_wire::WireRequestInput& input_;
};

// Non-wrapping monotonic instance ID allocator (returns 0 on exhaustion).
inline std::uint64_t allocate_runtime_instance_id() noexcept {
    static std::atomic<std::uint64_t> next_id{1U};
    for (;;) {
        std::uint64_t cur = next_id.load(std::memory_order_relaxed);
        if (cur == 0U || cur == std::numeric_limits<std::uint64_t>::max()) {
            return 0U;
        }
        if (next_id.compare_exchange_weak(cur, cur + 1U, std::memory_order_acq_rel)) {
            return cur;
        }
    }
}

inline std::uint64_t steady_now_ms() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

// The final synchronous handoff has a state check at the validated-transport
// boundary, after HTTP validation and construction. A successful check is the
// linearization point for an already-started offline call. No mutex is held
// across the trusted callback. This is not a real-network cancellation guarantee.
class CheckedTransport final : public provider_http::IHttpTransport {
public:
    CheckedTransport(std::shared_ptr<provider_http::IHttpTransport> backend,
                     std::function<RuntimeError()> gate)
        : backend_(std::move(backend)), gate_(std::move(gate)) {}
    provider_http::HttpResponse execute(const provider_http::ValidatedHttpRequest& request,
                                        const provider_http::CancelToken& cancel) override {
        const auto err = gate_();
        if (err != RuntimeError::None) {
            provider_http::HttpResponse response;
            response.set_error(err == RuntimeError::Timeout
                ? provider_http::HttpError::Timeout : provider_http::HttpError::Cancelled);
            return response;
        }
        return backend_->execute(request, cancel);
    }
private:
    std::shared_ptr<provider_http::IHttpTransport> backend_;
    std::function<RuntimeError()> gate_;
};

}  // namespace detail

// Offline-only model service coordinator with monotonic internal config/context
// generations (immune to external rollback/ABA). Never touches real WinHTTP,
// OS credential stores, or host IME text buffers.
class ProviderRuntimeCoordinator {
public:
    ProviderRuntimeCoordinator(std::shared_ptr<config_store::IConfigStore> config_store,
                               std::shared_ptr<IWireCodec> wire_codec,
                               std::shared_ptr<provider_http::IHttpTransport> transport,
                               RuntimeConfig config = RuntimeConfig{})
        : instance_id_(detail::allocate_runtime_instance_id()),
          config_store_(std::move(config_store)),
          wire_codec_(std::move(wire_codec)),
          transport_(std::move(transport)),
          authority_binding_required_(config.require_authority_binding) {
        if (instance_id_ != 0U && validate_runtime_config(config)) {
            config_ = std::move(config);
            config_valid_ = true;
        } else {
            config_ = RuntimeConfig{};
            config_.enabled = false;
            config_valid_ = false;
        }
    }

    ProviderRuntimeCoordinator(const ProviderRuntimeCoordinator&) = delete;
    ProviderRuntimeCoordinator& operator=(const ProviderRuntimeCoordinator&) = delete;

    std::uint64_t instance_id() const noexcept { return instance_id_; }

    std::uint64_t current_config_generation() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_gen_;
    }

    std::uint64_t current_context_generation() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return context_gen_;
    }

    // Obtain all three authority fields under one lock. Callers bind the
    // exact stamp to the request before releasing their trusted settings/focus
    // transaction. Admission re-checks it under the same runtime mutex.
    RuntimeAuthorityStamp current_authority_stamp() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (exhausted_ || instance_id_ == 0 || !config_valid_ || !config_.enabled ||
            !host_ctx_.valid_focus || host_ctx_.session_id == 0 ||
            host_ctx_.context_auth != provider_wire::ContextAuthState::AuthorizedMinimal)
            return {};
        return {instance_id_, config_gen_, context_gen_};
    }

    std::size_t in_flight_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return in_flight_;
    }

    std::size_t total_requests_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return total_requests_;
    }

    // Returns false and fails closed if config is invalid or generation exhausted.
    // Note: total_requests_ and per-session request budgets are NEVER reset here.
    bool update_config(const RuntimeConfig& next_config) {
        std::lock_guard<std::mutex> lock(mutex_);
        cancel_in_flight_locked();
        if (exhausted_ || config_gen_ == std::numeric_limits<std::uint64_t>::max()) {
            exhausted_ = true;
            config_.enabled = false;
            return false;
        }
        ++config_gen_;
        latest_result_ = RuntimeResult{};
        // Binding is a monotonic property of this runtime instance. A faulty
        // trusted reload cannot reactivate the legacy unbound execution path.
        authority_binding_required_ = authority_binding_required_ || next_config.require_authority_binding;
        if ((authority_binding_required_ && !next_config.require_authority_binding) ||
            !validate_runtime_config(next_config)) {
            config_.enabled = false;
            config_valid_ = false;
            return false;
        }
        config_ = next_config;
        config_valid_ = true;
        consecutive_failures_ = 0U;
        return true;
    }

    bool update_host_context(const HostContextSnapshot& ctx) {
        std::lock_guard<std::mutex> lock(mutex_);
        cancel_in_flight_locked();
        if (exhausted_ || context_gen_ == std::numeric_limits<std::uint64_t>::max()) {
            exhausted_ = true;
            host_ctx_ = HostContextSnapshot{};
            return false;
        }
        ++context_gen_;
        latest_result_ = RuntimeResult{};
        const bool session_changed = (ctx.session_id != host_ctx_.session_id);
        host_ctx_ = ctx;
        if (session_changed) {
            latest_request_seq_ = 0U;
        }
        return true;
    }

    void invalidate_host_context() {
        std::lock_guard<std::mutex> lock(mutex_);
        cancel_in_flight_locked();
        if (context_gen_ < std::numeric_limits<std::uint64_t>::max()) {
            ++context_gen_;
        latest_result_ = RuntimeResult{};
        } else {
            exhausted_ = true;
        }
        host_ctx_ = HostContextSnapshot{};
        latest_request_seq_ = 0U;
    }

    // Host display gate: verifies result provenance, generation, and expiry.
    bool can_display_result(const RuntimeResult& res, std::uint64_t now_ms) const {
        if (!res.ok || res.error != RuntimeError::None || res.direct_commit_allowed) {
            return false;
        }
        if (res.candidates.empty() || now_ms >= res.expires_at_ms ||
            detail::steady_now_ms() >= res.expires_at_ms) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (exhausted_ || instance_id_ == 0U || !config_valid_ || !config_.enabled) {
            return false;
        }
        if (res.instance_id != instance_id_ ||
            res.config_generation != config_gen_ ||
            res.context_generation != context_gen_) {
            return false;
        }
        if (!host_ctx_.valid_focus ||
            host_ctx_.context_auth != provider_wire::ContextAuthState::AuthorizedMinimal ||
            host_ctx_.session_id == 0U ||
            res.session_id != host_ctx_.session_id ||
            res.revision_id != host_ctx_.revision_id ||
            res.request_seq != latest_request_seq_ ||
            !latest_result_.ok || res.candidates != latest_result_.candidates ||
            res.expires_at_ms != latest_result_.expires_at_ms ||
            res.http_status != latest_result_.http_status ||
            res.elapsed_ms != latest_result_.elapsed_ms ||
            res.error_category != latest_result_.error_category) {
            return false;
        }
        return true;
    }

    RuntimeResult execute(const RuntimeRequest& req,
                          const provider_http::CancelToken& cancel) {
        const auto start = std::chrono::steady_clock::now();
        RuntimeResult result;
        result.instance_id = instance_id_;
        result.session_id = req.session_id;
        result.revision_id = req.revision_id;
        result.request_seq = req.request_seq;
        result.direct_commit_allowed = false;

        if (req.model_id.size() > provider_wire::WireLimits::kMaxModelIdLen + 7U ||
            req.pinyin.size() > provider_wire::WireLimits::kMaxPinyinLen ||
            req.request_id.size() > provider_wire::WireLimits::kMaxRequestIdLen ||
            req.minimal_context.size() > provider_wire::WireLimits::kMaxContextBytes) {
            result.set_error(RuntimeError::InvalidRequest);
            return result;
        }
        if (instance_id_ == 0U) {
            result.set_error(RuntimeError::GenerationExhausted);
            return result;
        }
        if (!config_store_ || !wire_codec_ || !transport_) {
            result.set_error(RuntimeError::InvalidRequest);
            return result;
        }
        if (cancel.is_cancelled()) {
            result.set_error(RuntimeError::Cancelled);
            return result;
        }

        // Scoped linked token lets an already-started cooperative transport see
        // caller cancellation OR coordinator revocation. The caller's token is
        // never mutated, and the child lives until after slot unregistration.
        provider_http::CancelToken transport_cancel(&cancel);
        std::size_t slot = kHardMaxInFlight;
        // Checkpoint 1: admission & slot reservation under mutex.
        RuntimeConfig cfg;
        config_store::ConfigKey cred_key;
        std::uint64_t admitted_cfg_gen = 0U;
        std::uint64_t admitted_ctx_gen = 0U;
        std::string normalized_model_id;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            admitted_cfg_gen = config_gen_;
            admitted_ctx_gen = context_gen_;
            result.config_generation = admitted_cfg_gen;
            result.context_generation = admitted_ctx_gen;

            if (exhausted_) {
                result.set_error(RuntimeError::GenerationExhausted);
                return result;
            }
            if (!config_valid_) {
                result.set_error(RuntimeError::InvalidConfig);
                return result;
            }
            if (!config_.enabled) {
                result.set_error(RuntimeError::DisabledByDefault);
                return result;
            }
            if (config_.require_authority_binding || !req.authority.empty()) {
                if (!req.authority.complete()) {
                    result.set_error(RuntimeError::InvalidRequest);
                    return result;
                }
                if (req.authority.instance_id != instance_id_ ||
                    req.authority.context_generation != admitted_ctx_gen) {
                    result.set_error(RuntimeError::StaleResultDropped);
                    return result;
                }
                if (req.authority.config_generation != admitted_cfg_gen) {
                    result.set_error(RuntimeError::ConfigChangedDropped);
                    return result;
                }
            }
            // This first authoritative Worker path is deliberately pinyin-only.
            // UI preferences alone do not grant consent to read surrounding text.
            if (config_.require_authority_binding && (req.include_context || !req.minimal_context.empty())) {
                result.set_error(RuntimeError::InvalidContext);
                return result;
            }
            if (req.provider == provider_wire::ProviderKind::OpenAiCompatible) {
                if (!config_.openai_enabled) {
                    result.set_error(RuntimeError::ProviderDisabled);
                    return result;
                }
                cred_key = config_.openai_key;
            } else if (req.provider == provider_wire::ProviderKind::Gemini) {
                if (!config_.gemini_enabled) {
                    result.set_error(RuntimeError::ProviderDisabled);
                    return result;
                }
                cred_key = config_.gemini_key;
            } else {
                result.set_error(RuntimeError::InvalidRequest);
                return result;
            }

            if (!host_ctx_.valid_focus ||
                host_ctx_.context_auth != provider_wire::ContextAuthState::AuthorizedMinimal ||
                host_ctx_.session_id == 0U ||
                req.session_id != host_ctx_.session_id ||
                req.revision_id != host_ctx_.revision_id) {
                result.set_error(RuntimeError::InvalidContext);
                return result;
            }

            if (req.request_seq == 0U || req.request_seq <= latest_request_seq_) {
                result.set_error(RuntimeError::StaleResultDropped);
                return result;
            }

            if (consecutive_failures_ >= config_.limits.max_consecutive_failures) {
                result.set_error(RuntimeError::CircuitBreakerOpen);
                return result;
            }

            if (total_requests_ >= config_.limits.max_total_requests ||
                total_requests_ == std::numeric_limits<std::size_t>::max()) {
                result.set_error(RuntimeError::BudgetExceeded);
                return result;
            }

            auto sess_it = session_request_counts_.find(req.session_id);
            if (sess_it != session_request_counts_.end() &&
                (sess_it->second >= config_.limits.max_requests_per_session ||
                 sess_it->second == std::numeric_limits<std::size_t>::max())) {
                result.set_error(RuntimeError::BudgetExceeded);
                return result;
            }

            if (in_flight_ >= config_.limits.max_in_flight) {
                result.set_error(RuntimeError::ConcurrencyLimitExceeded);
                return result;
            }

            // Pre-validate model_id & wire input BEFORE reserving budget or reading credential.
            if (req.provider == provider_wire::ProviderKind::Gemini) {
                if (!normalize_gemini_model_id(req.model_id, normalized_model_id)) {
                    result.set_error(RuntimeError::InvalidModelId);
                    return result;
                }
            } else {
                normalized_model_id = req.model_id;
            }

            if (config_.require_authority_binding && normalized_model_id != config_.bound_model_id) {
                result.set_error(RuntimeError::InvalidModelId);
                return result;
            }

            provider_wire::WireRequestInput pre_in;
            detail::WireInputWiper pre_input_wiper{pre_in};
            pre_in.request_id = req.request_id;
            pre_in.provider = req.provider;
            pre_in.model_id = normalized_model_id;
            pre_in.pinyin = req.pinyin;
            pre_in.cloud_calls_enabled = true;
            pre_in.include_context = req.include_context;
            pre_in.minimal_context = req.minimal_context;
            pre_in.context_auth = provider_wire::ContextAuthState::AuthorizedMinimal;
            pre_in.max_output_tokens = req.max_output_tokens;
            pre_in.cancelled = false;
            const auto pre_validation = provider_wire::validate_request_input(pre_in);
            pre_input_wiper.wipe();
            if (pre_validation != provider_wire::WireError::Ok) {
                result.set_error(RuntimeError::InvalidRequest);
                return result;
            }

            // Recheck caller cancellation and find the fixed-capacity slot
            // before superseding anything. A rejected request must not cancel
            // the valid current one or consume its budget.
            if (cancel.is_cancelled()) {
                result.set_error(RuntimeError::Cancelled);
                return result;
            }
            for (std::size_t i = 0U; i < active_cancels_.size(); ++i) {
                if (active_cancels_[i] == nullptr) { slot = i; break; }
            }
            if (slot == active_cancels_.size()) {
                result.set_error(RuntimeError::ConcurrencyLimitExceeded);
                return result;
            }
            // A new session occupies tracking capacity only after all other
            // admission checks have succeeded. Never reserve for invalid or
            // concurrency-rejected requests.
            if (sess_it == session_request_counts_.end() &&
                session_request_counts_.size() >= kHardMaxTrackedSessions) {
                result.set_error(RuntimeError::BudgetExceeded);
                return result;
            }
            cfg = config_;
            RuntimeResult empty_result;
            if (sess_it == session_request_counts_.end()) {
                sess_it = session_request_counts_.emplace(req.session_id, 0U).first;
            }
            latest_result_ = std::move(empty_result);
            cancel_in_flight_locked();
            active_cancels_[slot] = &transport_cancel;
            latest_request_seq_ = req.request_seq;
            ++in_flight_;
            ++total_requests_;
            ++(sess_it->second);
        }

        // RAII guard ensures in-flight slot is released on any exit/exception path.
        struct InFlightGuard {
            ProviderRuntimeCoordinator* self;
            std::size_t slot;
            ~InFlightGuard() noexcept {
                std::lock_guard<std::mutex> lock(self->mutex_);
                self->active_cancels_[slot] = nullptr;
                --self->in_flight_;
            }
        } in_flight_guard{this, slot};

        const auto deadline = start + std::chrono::milliseconds(cfg.limits.timeout_ms);

        try {
            // Checkpoint 2: verify generation before reading synthetic credential.
            if (auto err = check_active_state(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                err != RuntimeError::None) {
                result.set_error(err);
                return result;
            }

            if (std::chrono::steady_clock::now() >= deadline) {
                result.set_error(RuntimeError::Timeout);
                return result;
            }
            config_store::ConfigReadResult cred_res = config_store_->read(cred_key);
            if (cred_res.status == config_store::StoreStatus::NotFound) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::MissingCredential);
                return result;
            }
            if (cred_res.status != config_store::StoreStatus::Ok || cred_res.value.empty()) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::CredentialStoreError);
                return result;
            }

            // Build wire request after verifying state again.
            if (auto err = check_active_state(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                err != RuntimeError::None) {
                cred_res.value.clear();
                result.set_error(err);
                return result;
            }

            if (std::chrono::steady_clock::now() >= deadline) {
                result.set_error(RuntimeError::Timeout);
                return result;
            }
            provider_wire::WireRequestInput wire_in;
            detail::WireInputWiper wire_input_wiper{wire_in};
            wire_in.request_id = req.request_id;
            wire_in.provider = req.provider;
            wire_in.model_id = normalized_model_id;
            wire_in.pinyin = req.pinyin;
            wire_in.cloud_calls_enabled = true;
            wire_in.include_context = req.include_context;
            wire_in.minimal_context = req.minimal_context;
            wire_in.context_auth = provider_wire::ContextAuthState::AuthorizedMinimal;
            wire_in.max_output_tokens = req.max_output_tokens;
            wire_in.cancelled = cancel.is_cancelled();

            auto wire_req = wire_codec_->build_request(wire_in);
            wire_input_wiper.wipe();
            // Wire payload owns potentially sensitive pinyin/context bytes.
            // Wipe errors before the object is released; success moves it
            // into the single-use HttpRequest which erases it after send.
            struct WireBodyWiper {
                std::string& body;
                ~WireBodyWiper() noexcept { provider_http::wipe_string(body); }
            } wire_body_wiper{wire_req.body_json};
            if (!wire_req.ok || wire_req.error != provider_wire::WireError::Ok) {
                cred_res.value.clear();
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(
                    wire_req.error == provider_wire::WireError::Cancelled
                        ? RuntimeError::Cancelled
                        : RuntimeError::WireBuildFailed);
                return result;
            }

            if (wire_req.provider != req.provider ||
                wire_req.model_id != normalized_model_id ||
                wire_req.request_id != req.request_id ||
                wire_req.max_output_tokens != req.max_output_tokens ||
                wire_req.body_json.empty()) {
                cred_res.value.clear();
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::WireContractMismatch);
                return result;
            }

            // Checkpoint 3: immediately before dispatch to FakeTransport, re-verify
            // state and compute remaining wall deadline (do not restart full timeout).
            if (auto err = check_active_state(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                err != RuntimeError::None) {
                cred_res.value.clear();
                result.set_error(err);
                return result;
            }

            const auto before_dispatch = std::chrono::steady_clock::now();
            if (before_dispatch >= deadline) {
                cred_res.value.clear();
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::Timeout);
                return result;
            }
            const auto remaining_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - before_dispatch)
                    .count();
            if (remaining_ms < static_cast<long long>(kHardMinTimeoutMs)) {
                cred_res.value.clear();
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::Timeout);
                return result;
            }

            provider_http::HttpRequest http_req;
            if (req.provider == provider_wire::ProviderKind::OpenAiCompatible) {
                http_req.host = provider_http::ProviderHost::OpenAi;
                http_req.path = "/v1/chat/completions";
            } else {
                http_req.host = provider_http::ProviderHost::Gemini;
                http_req.path = "/v1beta/models/" + normalized_model_id + ":generateContent";
            }
            http_req.scheme = "https";
            http_req.port = 443U;
            http_req.method = provider_http::HttpMethod::Post;
            http_req.headers.push_back({"Content-Type", "application/json"});
            http_req.headers.push_back({"Accept", "application/json"});
            http_req.body = std::move(wire_req.body_json);
            http_req.timeout_ms = static_cast<std::uint32_t>(remaining_ms);
            http_req.max_response_bytes = cfg.limits.max_response_bytes;
            http_req.ephemeral_api_key.assign(
                reinterpret_cast<const char*>(cred_res.value.data()),
                cred_res.value.size());
            cred_res.value.clear();

            provider_http::HttpSecurityPolicy http_policy;
            http_policy.enabled = true;
            http_policy.allow_redirects = false;
            http_policy.allow_custom_proxy = false;
            http_policy.relax_tls_verification = false;
            http_policy.limits.max_request_bytes = cfg.limits.max_request_bytes;
            http_policy.limits.max_response_bytes = cfg.limits.max_response_bytes;
            http_policy.limits.min_timeout_ms = kHardMinTimeoutMs;
            http_policy.limits.max_timeout_ms = kHardMaxTimeoutMs;
            http_policy.limits.default_timeout_ms = http_req.timeout_ms;

            auto checked = std::make_shared<detail::CheckedTransport>(transport_, [&]() {
                const auto error = check_active_state(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                if (error != RuntimeError::None) return error;
                return std::chrono::steady_clock::now() >= deadline
                    ? RuntimeError::Timeout : RuntimeError::None;
            });
            provider_http::ProviderHttpClient http_client(checked, http_policy);
            auto http_resp = http_client.send(http_req, transport_cancel);
            struct ResponseBodyWiper {
                std::string& body;
                ~ResponseBodyWiper() noexcept { provider_http::wipe_string(body); }
            } response_body_wiper{http_resp.body};
            result.http_status = http_resp.http_status;
            result.elapsed_ms = http_resp.elapsed_ms;
            if (auto err = check_active_state(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                err != RuntimeError::None) {
                result.set_error(err);
                return result;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::Timeout);
                return result;
            }

            if (http_resp.error == provider_http::HttpError::Cancelled) {
                result.set_error(RuntimeError::Cancelled);
                return result;
            }
            if (http_resp.error == provider_http::HttpError::Timeout) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::Timeout);
                return result;
            }
            if (!http_resp.ok()) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::HttpFailed);
                return result;
            }

            // Parse response and verify contract match.
            const provider_wire::WireParseResult parsed =
                wire_codec_->parse_response(req.provider, req.request_id, http_resp.body);
            if (!parsed.ok || parsed.error != provider_wire::WireError::Ok) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::WireParseFailed);
                return result;
            }
            if (parsed.cancelled) {
                result.set_error(RuntimeError::Cancelled);
                return result;
            }
            if (parsed.request_id != req.request_id) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::WireContractMismatch);
                return result;
            }

            std::vector<std::string> clean_candidates;
            if (provider_wire::validate_and_dedup_candidates(
                    parsed.candidates, clean_candidates) != provider_wire::WireError::Ok) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::WireParseFailed);
                return result;
            }

            // Checkpoint 4: post-flight re-verification under lock.
            if (auto err = check_active_state(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                err != RuntimeError::None) {
                result.set_error(err);
                return result;
            }

            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
                result.set_error(RuntimeError::Timeout);
                return result;
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (exhausted_ || cancel.is_cancelled()) {
                    result.set_error(exhausted_ ? RuntimeError::GenerationExhausted : RuntimeError::Cancelled);
                    return result;
                }
                if (config_gen_ != admitted_cfg_gen || !config_valid_ || !config_.enabled) {
                    result.set_error(RuntimeError::ConfigChangedDropped);
                    return result;
                }
                if (context_gen_ != admitted_ctx_gen ||
                    !host_ctx_.valid_focus ||
                    host_ctx_.context_auth != provider_wire::ContextAuthState::AuthorizedMinimal ||
                    host_ctx_.session_id != req.session_id ||
                    host_ctx_.revision_id != req.revision_id ||
                    req.request_seq != latest_request_seq_) {
                    result.set_error(RuntimeError::StaleResultDropped);
                    return result;
                }
                const auto published_ms = detail::steady_now_ms();
                if (std::chrono::steady_clock::now() >= deadline ||
                    published_ms > std::numeric_limits<std::uint64_t>::max() - cfg.limits.candidate_ttl_ms) {
                    result.set_error(RuntimeError::Timeout);
                    return result;
                }
                result.ok = true;
                result.error = RuntimeError::None;
                result.error_category = runtime_error_name(RuntimeError::None);
                result.candidates = std::move(clean_candidates);
                result.expires_at_ms = published_ms + cfg.limits.candidate_ttl_ms;
                result.direct_commit_allowed = false;
                latest_result_ = result;
                consecutive_failures_ = 0U;
            }
            return result;
        } catch (...) {
            record_failure_for_gen(admitted_cfg_gen, admitted_ctx_gen, req, cancel);
            result.set_error(RuntimeError::InternalException);
            return result;
        }
    }

    RuntimeResult execute(const RuntimeRequest& req) {
        provider_http::CancelToken never_cancelled;
        return execute(req, never_cancelled);
    }

private:
    // Called only under mutex_: every pointer belongs to a currently admitted
    // execute() stack frame. Unregistration happens under the same mutex
    // before the stack token is destroyed. This operation cannot call back
    // into an external transport or block on a transport lock.
    void cancel_in_flight_locked() noexcept {
        for (auto* token : active_cancels_) {
            if (token != nullptr) token->cancel();
        }
    }

    RuntimeError check_active_state(std::uint64_t expected_cfg_gen,
                                    std::uint64_t expected_ctx_gen,
                                    const RuntimeRequest& req,
                                    const provider_http::CancelToken& cancel) const {
        if (cancel.is_cancelled()) {
            return RuntimeError::Cancelled;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (exhausted_) {
            return RuntimeError::GenerationExhausted;
        }
        if (config_gen_ != expected_cfg_gen || !config_valid_ || !config_.enabled) {
            return RuntimeError::ConfigChangedDropped;
        }
        if (context_gen_ != expected_ctx_gen ||
            !host_ctx_.valid_focus ||
            host_ctx_.context_auth != provider_wire::ContextAuthState::AuthorizedMinimal ||
            host_ctx_.session_id != req.session_id ||
            host_ctx_.revision_id != req.revision_id ||
            req.request_seq != latest_request_seq_) {
            return RuntimeError::StaleResultDropped;
        }
        return RuntimeError::None;
    }

    // Old-generation failures never pollute a newer config generation's breaker.
    void record_failure_for_gen(std::uint64_t expected_cfg_gen, std::uint64_t expected_ctx_gen,
                                const RuntimeRequest& req, const provider_http::CancelToken& cancel) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!cancel.is_cancelled() && !exhausted_ && config_gen_ == expected_cfg_gen &&
            context_gen_ == expected_ctx_gen && latest_request_seq_ == req.request_seq &&
            host_ctx_.valid_focus && host_ctx_.session_id == req.session_id &&
            host_ctx_.revision_id == req.revision_id &&
            consecutive_failures_ < std::numeric_limits<std::size_t>::max()) {
            ++consecutive_failures_;
        }
    }

    const std::uint64_t instance_id_ = 0U;
    mutable std::mutex mutex_;
    std::shared_ptr<config_store::IConfigStore> config_store_;
    std::shared_ptr<IWireCodec> wire_codec_;
    std::shared_ptr<provider_http::IHttpTransport> transport_;
    RuntimeConfig config_;
    bool authority_binding_required_ = false;
    bool config_valid_ = false;
    bool exhausted_ = false;
    HostContextSnapshot host_ctx_;
    std::uint64_t config_gen_ = 1U;
    std::uint64_t context_gen_ = 1U;
    std::uint64_t latest_request_seq_ = 0U;
    std::size_t in_flight_ = 0U;
    std::array<provider_http::CancelToken*, kHardMaxInFlight> active_cancels_{};
    std::size_t total_requests_ = 0U;
    std::unordered_map<std::uint64_t, std::size_t> session_request_counts_;
    std::size_t consecutive_failures_ = 0U;
    RuntimeResult latest_result_;
};

}  // namespace hagemi::provider_runtime