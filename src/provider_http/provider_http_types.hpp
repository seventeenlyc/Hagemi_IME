#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace hagemi::provider_runtime { class ProviderRuntimeCoordinator; }

namespace hagemi::provider_http {

// Hard non-overridable upper/lower bounds (prevents DWORD/int overflow and DoS).
inline constexpr std::size_t kHardMaxRequestBytes = 1U * 1024U * 1024U;
inline constexpr std::size_t kHardMaxResponseBytes = 2U * 1024U * 1024U;
inline constexpr std::size_t kHardMaxHeaderCount = 2U;
inline constexpr std::size_t kHardMaxHeaderNameBytes = 32U;
inline constexpr std::size_t kHardMaxHeaderValueBytes = 64U;
inline constexpr std::size_t kHardMaxPathBytes = 256U;
inline constexpr std::size_t kHardMaxModelNameBytes = 128U;
inline constexpr std::size_t kHardMaxCredentialBytes = 512U;
inline constexpr std::uint32_t kHardMinTimeoutMs = 50U;
inline constexpr std::uint32_t kHardMaxTimeoutMs = 60000U;

enum class ProviderHost {
    OpenAi,
    Gemini,
};

enum class HttpMethod {
    Post,
    Get,
};

enum class HttpError {
    None = 0,
    DisabledByDefault,
    InvalidScheme,
    InvalidHost,
    InvalidPort,
    InvalidMethod,
    InvalidPath,
    InvalidHeader,
    InvalidTimeout,
    RequestBodyTooLarge,
    RedirectForbidden,
    CustomProxyForbidden,
    TlsRelaxationForbidden,
    MissingCredential,
    CredentialRejected,
    InvalidState,
    Cancelled,
    Timeout,
    ResponseTooLarge,
    NetworkError,
    HttpStatusError,
    TransportException,
    UnsupportedPlatform,
};

inline const char* error_to_string(HttpError err) noexcept {
    switch (err) {
        case HttpError::None: return "None";
        case HttpError::DisabledByDefault: return "DisabledByDefault";
        case HttpError::InvalidScheme: return "InvalidScheme";
        case HttpError::InvalidHost: return "InvalidHost";
        case HttpError::InvalidPort: return "InvalidPort";
        case HttpError::InvalidMethod: return "InvalidMethod";
        case HttpError::InvalidPath: return "InvalidPath";
        case HttpError::InvalidHeader: return "InvalidHeader";
        case HttpError::InvalidTimeout: return "InvalidTimeout";
        case HttpError::RequestBodyTooLarge: return "RequestBodyTooLarge";
        case HttpError::RedirectForbidden: return "RedirectForbidden";
        case HttpError::CustomProxyForbidden: return "CustomProxyForbidden";
        case HttpError::TlsRelaxationForbidden: return "TlsRelaxationForbidden";
        case HttpError::MissingCredential: return "MissingCredential";
        case HttpError::CredentialRejected: return "CredentialRejected";
        case HttpError::InvalidState: return "InvalidState";
        case HttpError::Cancelled: return "Cancelled";
        case HttpError::Timeout: return "Timeout";
        case HttpError::ResponseTooLarge: return "ResponseTooLarge";
        case HttpError::NetworkError: return "NetworkError";
        case HttpError::HttpStatusError: return "HttpStatusError";
        case HttpError::TransportException: return "TransportException";
        case HttpError::UnsupportedPlatform: return "UnsupportedPlatform";
    }
    return "Unknown";
}

inline const char* canonical_host_for(ProviderHost host) noexcept {
    switch (host) {
        case ProviderHost::OpenAi: return "api.openai.com";
        case ProviderHost::Gemini: return "generativelanguage.googleapis.com";
    }
    return "";
}

inline bool is_allowed_host_string(const std::string& host_str) noexcept {
    return host_str == "api.openai.com" ||
           host_str == "generativelanguage.googleapis.com";
}

inline bool host_matches_canonical(ProviderHost host, const std::string& host_str) noexcept {
    const char* expected = canonical_host_for(host);
    return expected[0] != '\0' && host_str == expected;
}

inline void wipe_string(std::string& s) noexcept {
    if (!s.empty()) {
        volatile char* p = &s[0];
        for (std::size_t i = 0; i < s.size(); ++i) {
            p[i] = '\0';
        }
        s.clear();
        // Overwrite live bytes before clear; no allocation or shrinking here.
    }
}

struct HttpLimits {
    std::size_t max_request_bytes = 256U * 1024U;
    std::size_t max_response_bytes = 512U * 1024U;
    std::size_t max_header_count = kHardMaxHeaderCount;
    std::size_t max_header_name_bytes = kHardMaxHeaderNameBytes;
    std::size_t max_header_value_bytes = kHardMaxHeaderValueBytes;
    std::size_t max_path_bytes = kHardMaxPathBytes;
    std::size_t max_credential_bytes = kHardMaxCredentialBytes;
    std::uint32_t min_timeout_ms = kHardMinTimeoutMs;
    std::uint32_t max_timeout_ms = kHardMaxTimeoutMs;
    std::uint32_t default_timeout_ms = 10000U;
};

struct HttpSecurityPolicy {
    bool enabled = false;
    bool allow_redirects = false;
    bool allow_custom_proxy = false;
    bool relax_tls_verification = false;
    HttpLimits limits{};
};

struct HttpHeader {
    std::string name;
    std::string value;
};

struct HttpRequest {
    ProviderHost host = ProviderHost::OpenAi;
    std::string host_override;
    std::string scheme = "https";
    std::uint16_t port = 443U;
    HttpMethod method = HttpMethod::Post;
    std::string path = "/v1/responses";
    std::vector<HttpHeader> headers;
    std::string body;
    std::uint32_t timeout_ms = 10000U;
    std::size_t max_response_bytes = 0U;
    std::string ephemeral_api_key;

    HttpRequest() = default;
    HttpRequest(const HttpRequest&) = delete;
    HttpRequest& operator=(const HttpRequest&) = delete;

    HttpRequest(HttpRequest&& other) noexcept
        : host(other.host),
          host_override(std::move(other.host_override)),
          scheme(std::move(other.scheme)),
          port(other.port),
          method(other.method),
          path(std::move(other.path)),
          headers(std::move(other.headers)),
          body(std::move(other.body)),
          timeout_ms(other.timeout_ms),
          max_response_bytes(other.max_response_bytes),
          ephemeral_api_key(std::move(other.ephemeral_api_key)) {
        other.wipe_payload();
    }

    HttpRequest& operator=(HttpRequest&& other) noexcept {
        if (this != &other) {
            wipe_payload();
            host = other.host;
            host_override = std::move(other.host_override);
            scheme = std::move(other.scheme);
            port = other.port;
            method = other.method;
            path = std::move(other.path);
            headers = std::move(other.headers);
            body = std::move(other.body);
            timeout_ms = other.timeout_ms;
            max_response_bytes = other.max_response_bytes;
            ephemeral_api_key = std::move(other.ephemeral_api_key);
            other.wipe_payload();
        }
        return *this;
    }

    ~HttpRequest() noexcept {
        wipe_payload();
    }

    void wipe_credential() noexcept {
        wipe_string(ephemeral_api_key);
    }

    // HTTP body may carry typed text, audio or a transcript. Treat every
    // attempt as one-shot and clear owned live bytes along with the key.
    // No claim is made about copies in caller/OS/allocator storage.
    void wipe_payload() noexcept {
        wipe_credential();
        wipe_string(body);
    }

    // Fixed tokens only: never emits arbitrary scheme, host_override, path, or credentials.
    std::string debug_redacted_summary() const {
        const char* m = (method == HttpMethod::Post) ? "POST" : "invalid";
        const char* s = (scheme == "https") ? "https" : "invalid";
        const char* p = (port == 443U) ? "443" : "invalid";
        const char* h = host_override.empty()
                            ? (canonical_host_for(host)[0] != '\0' ? canonical_host_for(host)
                                                                   : "invalid")
                            : "override_rejected";
        return std::string("method=") + m +
               " scheme=" + s +
               " host=" + h +
               " port=" + p +
               " headers_count=" + std::to_string(headers.size()) +
               " body_len=" + std::to_string(body.size()) +
               " timeout_ms=" + std::to_string(timeout_ms) +
               " api_key=<redacted>";
    }
};

struct HttpResponse {
    HttpError error = HttpError::None;
    int http_status = 0;
    std::string body;
    std::uint64_t elapsed_ms = 0U;
    std::size_t bytes_received = 0U;
    // Fixed category string only (never arbitrary exception text or server details).
    std::string error_category;

    bool ok() const noexcept {
        return error == HttpError::None && http_status >= 200 && http_status < 300;
    }

    void set_error(HttpError err) {
        error = err;
        if (err != HttpError::None) {
            wipe_string(body);
        }
        error_category = error_to_string(err);
    }
};

// Monotonic one-shot cancel token: once cancelled, it can never be reset.
class CancelToken {
public:
    CancelToken() noexcept = default;
    CancelToken(const CancelToken&) = delete;
    CancelToken& operator=(const CancelToken&) = delete;

    void cancel() noexcept {
        cancelled_.store(true, std::memory_order_release);
    }

    bool is_cancelled() const noexcept {
        return cancelled_.load(std::memory_order_acquire) ||
               (parent_ != nullptr && parent_->is_cancelled());
    }

private:
    friend class hagemi::provider_runtime::ProviderRuntimeCoordinator;
    // Only the coordinator's scoped execute frame can borrow a caller token;
    // the borrowed parent must outlive this child. No public link constructor.
    explicit CancelToken(const CancelToken* borrowed_parent) noexcept
        : parent_(borrowed_parent) {}
    const CancelToken* const parent_ = nullptr;
    std::atomic<bool> cancelled_{false};
};

namespace detail {

inline char to_lower_ascii(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

inline bool iequals_ascii(const std::string& a, const char* b) noexcept {
    std::size_t i = 0;
    for (; i < a.size() && b[i] != '\0'; ++i) {
        if (to_lower_ascii(a[i]) != to_lower_ascii(b[i])) {
            return false;
        }
    }
    return i == a.size() && b[i] == '\0';
}

inline bool is_ctl_or_space(unsigned char c) noexcept {
    return c <= 0x20U || c == 0x7FU;
}

inline bool is_model_name_char(unsigned char c) noexcept {
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-';
}

inline bool has_ctl_chars(const std::string& s) noexcept {
    for (unsigned char c : s) {
        if (c < 0x20U || c == 0x7FU) {
            return true;
        }
    }
    return false;
}

}  // namespace detail

inline HttpError validate_limits(const HttpLimits& limits) noexcept {
    if (limits.max_request_bytes == 0U || limits.max_request_bytes > kHardMaxRequestBytes) {
        return HttpError::InvalidState;
    }
    if (limits.max_response_bytes == 0U || limits.max_response_bytes > kHardMaxResponseBytes) {
        return HttpError::InvalidState;
    }
    if (limits.max_header_count > kHardMaxHeaderCount ||
        limits.max_header_name_bytes == 0U ||
        limits.max_header_name_bytes > kHardMaxHeaderNameBytes ||
        limits.max_header_value_bytes == 0U ||
        limits.max_header_value_bytes > kHardMaxHeaderValueBytes) {
        return HttpError::InvalidState;
    }
    if (limits.max_path_bytes == 0U || limits.max_path_bytes > kHardMaxPathBytes) {
        return HttpError::InvalidState;
    }
    if (limits.max_credential_bytes == 0U || limits.max_credential_bytes > kHardMaxCredentialBytes) {
        return HttpError::InvalidState;
    }
    if (limits.min_timeout_ms < kHardMinTimeoutMs ||
        limits.max_timeout_ms > kHardMaxTimeoutMs ||
        limits.max_timeout_ms < limits.min_timeout_ms ||
        limits.default_timeout_ms < limits.min_timeout_ms ||
        limits.default_timeout_ms > limits.max_timeout_ms) {
        return HttpError::InvalidState;
    }
    // Ensure safe conversion to signed int / DWORD for WinHTTP APIs.
    if (static_cast<std::uint64_t>(limits.max_timeout_ms) >
        static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        return HttpError::InvalidState;
    }
    if (static_cast<std::uint64_t>(limits.max_request_bytes) >
        static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
        return HttpError::InvalidState;
    }
    return HttpError::None;
}

inline HttpError validate_policy(const HttpSecurityPolicy& policy) noexcept {
    if (!policy.enabled) {
        return HttpError::DisabledByDefault;
    }
    if (policy.allow_redirects) {
        return HttpError::RedirectForbidden;
    }
    if (policy.allow_custom_proxy) {
        return HttpError::CustomProxyForbidden;
    }
    if (policy.relax_tls_verification) {
        return HttpError::TlsRelaxationForbidden;
    }
    return validate_limits(policy.limits);
}

inline HttpError validate_path_for_host(ProviderHost host,
                                        const std::string& path,
                                        std::size_t max_bytes) noexcept {
    if (path.empty() || path.size() > max_bytes || path.size() > kHardMaxPathBytes) {
        return HttpError::InvalidPath;
    }
    if (path[0] != '/') {
        return HttpError::InvalidPath;
    }
    // Forbid query, fragment, percent-encoding, backslash, traversal, scheme smuggling, CTL/space.
    if (path.find('?') != std::string::npos ||
        path.find('#') != std::string::npos ||
        path.find('%') != std::string::npos ||
        path.find('\\') != std::string::npos ||
        path.find("..") != std::string::npos ||
        path.find("://") != std::string::npos) {
        return HttpError::InvalidPath;
    }
    for (unsigned char c : path) {
        if (detail::is_ctl_or_space(c)) {
            return HttpError::InvalidPath;
        }
    }

    if (host == ProviderHost::OpenAi) {
        if (path == "/v1/chat/completions" || path == "/v1/responses") {
            return HttpError::None;
        }
        return HttpError::InvalidPath;
    }

    if (host == ProviderHost::Gemini) {
        static constexpr const char kPrefix[] = "/v1beta/models/";
        static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1U;
        static constexpr const char kSuffix[] = ":generateContent";
        static constexpr std::size_t kSuffixLen = sizeof(kSuffix) - 1U;

        if (path.size() <= kPrefixLen + kSuffixLen) {
            return HttpError::InvalidPath;
        }
        if (path.compare(0U, kPrefixLen, kPrefix) != 0) {
            return HttpError::InvalidPath;
        }
        if (path.compare(path.size() - kSuffixLen, kSuffixLen, kSuffix) != 0) {
            return HttpError::InvalidPath;
        }
        const std::size_t model_start = kPrefixLen;
        const std::size_t model_len = path.size() - kPrefixLen - kSuffixLen;
        if (model_len == 0U || model_len > kHardMaxModelNameBytes) {
            return HttpError::InvalidPath;
        }
        if (path[model_start] == '.') {
            return HttpError::InvalidPath;
        }
        for (std::size_t i = 0; i < model_len; ++i) {
            if (!detail::is_model_name_char(static_cast<unsigned char>(path[model_start + i]))) {
                return HttpError::InvalidPath;
            }
        }
        return HttpError::None;
    }

    return HttpError::InvalidHost;
}

inline HttpError validate_headers(const std::vector<HttpHeader>& headers,
                                  const HttpLimits& limits) noexcept {
    if (headers.size() > limits.max_header_count || headers.size() > kHardMaxHeaderCount) {
        return HttpError::InvalidHeader;
    }
    bool seen_content_type = false;
    bool seen_accept = false;

    for (const auto& h : headers) {
        if (h.name.empty() ||
            h.name.size() > limits.max_header_name_bytes ||
            h.name.size() > kHardMaxHeaderNameBytes ||
            detail::has_ctl_chars(h.name)) {
            return HttpError::InvalidHeader;
        }
        if (h.value.empty() ||
            h.value.size() > limits.max_header_value_bytes ||
            h.value.size() > kHardMaxHeaderValueBytes ||
            detail::has_ctl_chars(h.value)) {
            return HttpError::InvalidHeader;
        }

        if (detail::iequals_ascii(h.name, "Content-Type")) {
            if (seen_content_type || !detail::iequals_ascii(h.value, "application/json")) {
                return HttpError::InvalidHeader;
            }
            seen_content_type = true;
            continue;
        }

        if (detail::iequals_ascii(h.name, "Accept")) {
            if (seen_accept || !detail::iequals_ascii(h.value, "application/json")) {
                return HttpError::InvalidHeader;
            }
            seen_accept = true;
            continue;
        }

        // All other headers (Cookie, Host, Authorization, Proxy-*, etc.) are rejected.
        return HttpError::InvalidHeader;
    }

    return seen_content_type ? HttpError::None : HttpError::InvalidHeader;
}

inline HttpError validate_credential(const std::string& key,
                                     std::size_t max_bytes) noexcept {
    if (key.empty()) {
        return HttpError::MissingCredential;
    }
    if (key.size() > max_bytes || key.size() > kHardMaxCredentialBytes) {
        return HttpError::CredentialRejected;
    }
    for (unsigned char c : key) {
        if (c <= 0x20U || c >= 0x7FU) {
            return HttpError::CredentialRejected;
        }
    }
    return HttpError::None;
}

inline HttpError validate_request(const HttpRequest& req,
                                  const HttpSecurityPolicy& policy,
                                  std::string* resolved_host_out,
                                  std::size_t* effective_max_response_out) {
    const HttpError policy_err = validate_policy(policy);
    if (policy_err != HttpError::None) {
        return policy_err;
    }

    if (req.method != HttpMethod::Post) {
        return HttpError::InvalidMethod;
    }

    if (req.scheme != "https") {
        return HttpError::InvalidScheme;
    }

    if (req.port != 443U) {
        return HttpError::InvalidPort;
    }

    const std::string canonical = canonical_host_for(req.host);
    if (canonical.empty() || !is_allowed_host_string(canonical)) {
        return HttpError::InvalidHost;
    }

    if (!req.host_override.empty() && req.host_override != canonical) {
        return HttpError::InvalidHost;
    }

    const HttpError path_err =
        validate_path_for_host(req.host, req.path, policy.limits.max_path_bytes);
    if (path_err != HttpError::None) {
        return path_err;
    }

    const HttpError hdr_err = validate_headers(req.headers, policy.limits);
    if (hdr_err != HttpError::None) {
        return hdr_err;
    }

    if (req.timeout_ms < policy.limits.min_timeout_ms ||
        req.timeout_ms > policy.limits.max_timeout_ms ||
        req.timeout_ms > kHardMaxTimeoutMs) {
        return HttpError::InvalidTimeout;
    }

    if (req.body.empty()) return HttpError::InvalidState;
    if (req.body.size() > policy.limits.max_request_bytes ||
        req.body.size() > kHardMaxRequestBytes) {
        return HttpError::RequestBodyTooLarge;
    }

    std::size_t eff_max_resp = policy.limits.max_response_bytes;
    if (req.max_response_bytes != 0U) {
        if (req.max_response_bytes > policy.limits.max_response_bytes ||
            req.max_response_bytes > kHardMaxResponseBytes) {
            return HttpError::ResponseTooLarge;
        }
        eff_max_resp = req.max_response_bytes;
    }

    const HttpError cred_err =
        validate_credential(req.ephemeral_api_key, policy.limits.max_credential_bytes);
    if (cred_err != HttpError::None) {
        return cred_err;
    }

    if (resolved_host_out != nullptr) {
        *resolved_host_out = canonical;
    }
    if (effective_max_response_out != nullptr) {
        *effective_max_response_out = eff_max_resp;
    }
    return HttpError::None;
}

inline HttpError classify_http_status(int status) noexcept {
    if (status >= 200 && status < 300) {
        return HttpError::None;
    }
    if (status >= 300 && status < 400) {
        return HttpError::RedirectForbidden;
    }
    return HttpError::HttpStatusError;
}

}  // namespace hagemi::provider_http
