#pragma once

#include "../config_store/config_store_types.hpp"
#include "../provider_http/provider_http_types.hpp"
#include "../provider_wire/provider_wire_types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hagemi::provider_runtime {

// Hard non-overridable limits for the offline runtime coordinator.
inline constexpr std::size_t kHardMaxInFlight = 8U;
inline constexpr std::size_t kHardMaxRequestsPerSession = 1000U;
inline constexpr std::size_t kHardMaxTotalRequests = 10000U;
inline constexpr std::size_t kHardMaxConsecutiveFailures = 20U;
inline constexpr std::size_t kHardMaxRequestBytes = 64U * 1024U;
inline constexpr std::size_t kHardMaxResponseBytes = provider_wire::WireLimits::kMaxResponseBytes;
inline constexpr std::uint32_t kHardMinTimeoutMs = provider_http::kHardMinTimeoutMs;
inline constexpr std::uint32_t kHardMaxTimeoutMs = provider_http::kHardMaxTimeoutMs;
inline constexpr std::uint64_t kHardMaxCandidateTtlMs = 30000U;
inline constexpr std::uint64_t kDefaultCandidateTtlMs = 5000U;
inline constexpr std::size_t kHardMaxTrackedSessions = 128U;

enum class RuntimeError {
    None = 0,
    DisabledByDefault,
    ProviderDisabled,
    InvalidConfig,
    GenerationExhausted,
    InvalidContext,
    InvalidRequest,
    InvalidModelId,
    MissingCredential,
    CredentialStoreError,
    BudgetExceeded,
    ConcurrencyLimitExceeded,
    CircuitBreakerOpen,
    Cancelled,
    Timeout,
    WireBuildFailed,
    WireContractMismatch,
    HttpFailed,
    WireParseFailed,
    StaleResultDropped,
    ConfigChangedDropped,
    InternalException,
};

inline const char* runtime_error_name(RuntimeError err) noexcept {
    switch (err) {
        case RuntimeError::None: return "none";
        case RuntimeError::DisabledByDefault: return "disabled_by_default";
        case RuntimeError::ProviderDisabled: return "provider_disabled";
        case RuntimeError::InvalidConfig: return "invalid_config";
        case RuntimeError::GenerationExhausted: return "generation_exhausted";
        case RuntimeError::InvalidContext: return "invalid_context";
        case RuntimeError::InvalidRequest: return "invalid_request";
        case RuntimeError::InvalidModelId: return "invalid_model_id";
        case RuntimeError::MissingCredential: return "missing_credential";
        case RuntimeError::CredentialStoreError: return "credential_store_error";
        case RuntimeError::BudgetExceeded: return "budget_exceeded";
        case RuntimeError::ConcurrencyLimitExceeded: return "concurrency_limit_exceeded";
        case RuntimeError::CircuitBreakerOpen: return "circuit_breaker_open";
        case RuntimeError::Cancelled: return "cancelled";
        case RuntimeError::Timeout: return "timeout";
        case RuntimeError::WireBuildFailed: return "wire_build_failed";
        case RuntimeError::WireContractMismatch: return "wire_contract_mismatch";
        case RuntimeError::HttpFailed: return "http_failed";
        case RuntimeError::WireParseFailed: return "wire_parse_failed";
        case RuntimeError::StaleResultDropped: return "stale_result_dropped";
        case RuntimeError::ConfigChangedDropped: return "config_changed_dropped";
        case RuntimeError::InternalException: return "internal_exception";
    }
    return "unknown";
}

struct RuntimeLimits {
    std::size_t max_in_flight = 2U;
    std::size_t max_requests_per_session = 16U;
    std::size_t max_total_requests = 64U;
    std::size_t max_consecutive_failures = 5U;
    std::size_t max_request_bytes = 64U * 1024U;
    std::size_t max_response_bytes = provider_wire::WireLimits::kMaxResponseBytes;
    std::uint32_t timeout_ms = 2000U;
    std::uint64_t candidate_ttl_ms = kDefaultCandidateTtlMs;
};

struct RuntimeConfig {
    // Fail-closed defaults: all provider coordination is OFF.
    bool enabled = false;
    bool openai_enabled = false;
    bool gemini_enabled = false;
    // Production-candidate Worker requests are admitted only against one
    // trusted provider/model and an exact generation/instance stamp. Legacy
    // in-process synthetic model tests can retain unbound configuration.
    bool require_authority_binding = false;
    std::string bound_model_id;
    // Matches actual provider_wire Chat Completions contract.
    std::string openai_path = "/v1/chat/completions";
    // Strictly scoped credential keys (arbitrary service/name rejected).
    config_store::ConfigKey openai_key{"openai", "api_key"};
    config_store::ConfigKey gemini_key{"gemini", "api_key"};
    RuntimeLimits limits{};
};

inline bool is_valid_credential_key_for_provider(provider_wire::ProviderKind provider,
                                                 const config_store::ConfigKey& key) noexcept {
    if (provider == provider_wire::ProviderKind::OpenAiCompatible) {
        return key.service == "openai" && key.name == "api_key";
    }
    if (provider == provider_wire::ProviderKind::Gemini) {
        return key.service == "gemini" && key.name == "api_key";
    }
    return false;
}

inline bool validate_runtime_config(const RuntimeConfig& cfg) noexcept {
    if (cfg.require_authority_binding && cfg.enabled) {
        if (cfg.openai_enabled == cfg.gemini_enabled ||
            !provider_wire::is_valid_identifier(cfg.bound_model_id, provider_wire::WireLimits::kMaxModelIdLen) ||
            (cfg.gemini_enabled && (!provider_wire::is_valid_gemini_model(cfg.bound_model_id) ||
                cfg.bound_model_id.find('/') != std::string::npos))) return false;
    } else if (!cfg.bound_model_id.empty()) {
        return false;
    }
    if (cfg.openai_path != "/v1/chat/completions") {
        return false;
    }
    if (!is_valid_credential_key_for_provider(
            provider_wire::ProviderKind::OpenAiCompatible, cfg.openai_key)) {
        return false;
    }
    if (!is_valid_credential_key_for_provider(
            provider_wire::ProviderKind::Gemini, cfg.gemini_key)) {
        return false;
    }
    const auto& lim = cfg.limits;
    if (lim.max_in_flight == 0U || lim.max_in_flight > kHardMaxInFlight) {
        return false;
    }
    if (lim.max_requests_per_session == 0U ||
        lim.max_requests_per_session > kHardMaxRequestsPerSession) {
        return false;
    }
    if (lim.max_total_requests == 0U ||
        lim.max_total_requests > kHardMaxTotalRequests ||
        lim.max_total_requests < lim.max_requests_per_session) {
        return false;
    }
    if (lim.max_consecutive_failures == 0U ||
        lim.max_consecutive_failures > kHardMaxConsecutiveFailures) {
        return false;
    }
    if (lim.max_request_bytes == 0U || lim.max_request_bytes > kHardMaxRequestBytes) {
        return false;
    }
    if (lim.max_response_bytes == 0U || lim.max_response_bytes > kHardMaxResponseBytes) {
        return false;
    }
    if (lim.timeout_ms < kHardMinTimeoutMs || lim.timeout_ms > kHardMaxTimeoutMs) {
        return false;
    }
    if (lim.candidate_ttl_ms == 0U || lim.candidate_ttl_ms > kHardMaxCandidateTtlMs) {
        return false;
    }
    return true;
}

// Normalizes Gemini model_id by stripping at most one optional leading "models/" prefix
// and enforcing a strict single-segment identifier ([A-Za-z0-9._-], no leading '.').
inline bool normalize_gemini_model_id(const std::string& raw, std::string& out_single_segment) {
    static constexpr const char kPrefix[] = "models/";
    static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1U;

    std::string seg = raw;
    if (seg.compare(0U, kPrefixLen, kPrefix) == 0) {
        seg.erase(0U, kPrefixLen);
    }
    if (seg.empty() || seg.size() > provider_wire::WireLimits::kMaxModelIdLen || seg[0] == '.') {
        return false;
    }
    if (seg.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : seg) {
        const bool ok = (c >= 'a' && c <= 'z') ||
                        (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    out_single_segment = std::move(seg);
    return true;
}

struct HostContextSnapshot {
    std::uint64_t session_id = 0U;
    std::uint64_t revision_id = 0U;
    bool valid_focus = false;
    provider_wire::ContextAuthState context_auth = provider_wire::ContextAuthState::Unknown;
};

struct RuntimeAuthorityStamp {
    std::uint64_t instance_id = 0;
    std::uint64_t config_generation = 0;
    std::uint64_t context_generation = 0;
    bool empty() const noexcept {
        return instance_id == 0 && config_generation == 0 && context_generation == 0;
    }
    bool complete() const noexcept {
        return instance_id != 0 && config_generation != 0 && context_generation != 0;
    }
};

struct RuntimeRequest {
    std::uint64_t session_id = 0U;
    std::uint64_t revision_id = 0U;
    std::uint64_t request_seq = 0U;
    std::string request_id;
    provider_wire::ProviderKind provider = provider_wire::ProviderKind::Unspecified;
    std::string model_id;
    std::string pinyin;
    bool include_context = false;
    std::string minimal_context;
    std::size_t max_output_tokens = provider_wire::WireLimits::kDefaultOutputTokens;
    RuntimeAuthorityStamp authority;
};

struct RuntimeResult {
    bool ok = false;
    RuntimeError error = RuntimeError::None;
    std::string error_category = "none";
    std::uint64_t instance_id = 0U;
    std::uint64_t config_generation = 0U;
    std::uint64_t context_generation = 0U;
    std::uint64_t session_id = 0U;
    std::uint64_t revision_id = 0U;
    std::uint64_t request_seq = 0U;
    std::uint64_t expires_at_ms = 0U;
    std::vector<std::string> candidates;
    // Hard invariant: runtime only returns read-only suggestion candidates.
    bool direct_commit_allowed = false;
    std::uint64_t elapsed_ms = 0U;
    int http_status = 0;

    void set_error(RuntimeError err) {
        ok = false;
        error = err;
        error_category = runtime_error_name(err);
        candidates.clear();
        expires_at_ms = 0U;
        direct_commit_allowed = false;
    }
};

class IWireCodec {
public:
    virtual ~IWireCodec() = default;

    virtual provider_wire::WireRequestResult build_request(
        const provider_wire::WireRequestInput& input) const = 0;

    virtual provider_wire::WireParseResult parse_response(
        provider_wire::ProviderKind provider,
        const std::string& request_id,
        const std::string& response_body) const = 0;
};

}  // namespace hagemi::provider_runtime