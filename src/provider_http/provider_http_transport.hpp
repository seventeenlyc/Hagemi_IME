#pragma once

#include "provider_http_types.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hagemi::provider_http {

class ProviderHttpClient;

// Controlled-construction immutable validated request.
// Only ProviderHttpClient can mint a valid instance.
class ValidatedHttpRequest {
public:
    ValidatedHttpRequest(const ValidatedHttpRequest&) = delete;
    ValidatedHttpRequest& operator=(const ValidatedHttpRequest&) = delete;

    ValidatedHttpRequest(ValidatedHttpRequest&&) = delete;
    ValidatedHttpRequest& operator=(ValidatedHttpRequest&&) = delete;
    ~ValidatedHttpRequest() noexcept { wipe_string(body_); }

    bool is_verified() const noexcept { return verified_; }
    ProviderHost host() const noexcept { return host_; }
    const std::string& canonical_host() const noexcept { return canonical_host_; }
    std::uint16_t port() const noexcept { return port_; }
    HttpMethod method() const noexcept { return method_; }
    const std::string& path() const noexcept { return path_; }
    const std::vector<HttpHeader>& headers() const noexcept { return headers_; }
    const std::string& body() const noexcept { return body_; }
    std::uint32_t timeout_ms() const noexcept { return timeout_ms_; }
    std::size_t max_response_bytes() const noexcept { return max_response_bytes_; }
    const std::string& ephemeral_api_key() const noexcept { return ephemeral_api_key_; }
    std::chrono::steady_clock::time_point deadline() const noexcept { return deadline_; }

private:
    friend class ProviderHttpClient;

    ValidatedHttpRequest(ProviderHost host,
                         std::string canonical_host,
                         std::uint16_t port,
                         HttpMethod method,
                         std::string path,
                         std::vector<HttpHeader> headers,
                         const std::string& body,
                         std::uint32_t timeout_ms,
                         std::size_t max_response_bytes,
                         const std::string& ephemeral_api_key,
                         std::chrono::steady_clock::time_point deadline)
        : verified_(true),
          host_(host),
          canonical_host_(std::move(canonical_host)),
          port_(port),
          method_(method),
          path_(std::move(path)),
          headers_(std::move(headers)),
          body_(body),
          timeout_ms_(timeout_ms),
          max_response_bytes_(max_response_bytes),
          ephemeral_api_key_(ephemeral_api_key),
          deadline_(deadline) {}

    bool verified_ = false;
    ProviderHost host_ = ProviderHost::OpenAi;
    std::string canonical_host_;
    std::uint16_t port_ = 443U;
    HttpMethod method_ = HttpMethod::Post;
    std::string path_;
    std::vector<HttpHeader> headers_;
    std::string body_;
    std::uint32_t timeout_ms_ = 10000U;
    std::size_t max_response_bytes_ = 512U * 1024U;
    const std::string& ephemeral_api_key_; // borrowed only for synchronous trusted execute
    std::chrono::steady_clock::time_point deadline_{};
};

class IHttpTransport {
public:
    virtual ~IHttpTransport() = default;

    virtual HttpResponse execute(const ValidatedHttpRequest& req,
                                 const CancelToken& cancel) = 0;
};

class ProviderHttpClient {
public:
    explicit ProviderHttpClient(std::shared_ptr<IHttpTransport> transport,
                                HttpSecurityPolicy policy = HttpSecurityPolicy{})
        : transport_(std::move(transport)), policy_(policy) {}

    bool is_enabled() const noexcept {
        return validate_policy(policy_) == HttpError::None && transport_ != nullptr;
    }

    const HttpSecurityPolicy& policy() const noexcept {
        return policy_;
    }

    // One-shot mutable request: owned credential and JSON body are erased on
    // every return path, including rejection, cancellation and exceptions.
    HttpResponse send(HttpRequest& request, const CancelToken& cancel) const {
        struct PayloadWiper {
            HttpRequest& req;
            ~PayloadWiper() noexcept { req.wipe_payload(); }
        } wiper{request};
        try { return send_impl(request, cancel); }
        catch (...) { HttpResponse r; r.set_error(HttpError::TransportException); return r; }
    }

    HttpResponse send(HttpRequest& request) const {
        CancelToken never_cancelled;
        return send(request, never_cancelled);
    }

private:
    HttpResponse send_impl(const HttpRequest& request, const CancelToken& cancel) const {
        HttpResponse resp;

        if (!transport_) {
            resp.set_error(HttpError::InvalidState);
            return resp;
        }

        if (cancel.is_cancelled()) {
            resp.set_error(HttpError::Cancelled);
            return resp;
        }

        std::string resolved_host;
        std::size_t effective_max_response = 0U;
        const HttpError val_err = validate_request(
            request, policy_, &resolved_host, &effective_max_response);
        if (val_err != HttpError::None) {
            resp.set_error(val_err);
            return resp;
        }

        const auto start = std::chrono::steady_clock::now();
        const auto deadline = start + std::chrono::milliseconds(request.timeout_ms);

        ValidatedHttpRequest vreq(
            request.host,
            std::move(resolved_host),
            443U,
            request.method,
            request.path,
            request.headers,
            request.body,
            request.timeout_ms,
            effective_max_response,
            request.ephemeral_api_key,
            deadline);

        if(cancel.is_cancelled()) { resp.set_error(HttpError::Cancelled); return resp; }
        if(std::chrono::steady_clock::now()>=deadline) { resp.set_error(HttpError::Timeout); return resp; }
        try {
            resp = transport_->execute(vreq, cancel);
        } catch (...) {
            resp = HttpResponse{};
            resp.set_error(HttpError::TransportException);
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= start) {
            resp.elapsed_ms = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count());
        } else {
            resp.elapsed_ms = 0U;
        }

        // Normalize error outputs: clear body and keep only fixed category string.
        if (resp.error != HttpError::None) {
            resp.set_error(resp.error);
            return resp;
        }

        if (resp.bytes_received == 0U && !resp.body.empty()) {
            resp.bytes_received = resp.body.size();
        }

        if (cancel.is_cancelled()) {
            resp.set_error(HttpError::Cancelled);
            return resp;
        }

        if (now >= deadline) {
            resp.set_error(HttpError::Timeout);
            return resp;
        }

        if (resp.body.size() > vreq.max_response_bytes() ||
            resp.bytes_received > vreq.max_response_bytes()) {
            resp.set_error(HttpError::ResponseTooLarge);
            return resp;
        }

        if (resp.bytes_received != resp.body.size()) {
            resp.set_error(HttpError::InvalidState); return resp;
        }
        if (resp.http_status < 100 || resp.http_status > 599) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        const HttpError status_err = classify_http_status(resp.http_status);
        if (status_err != HttpError::None) {
            resp.set_error(status_err);
            return resp;
        }

        try {
            resp.error_category = error_to_string(HttpError::None);
        } catch (...) {
            wipe_string(resp.body);
            throw;
        }
        return resp;
    }

    std::shared_ptr<IHttpTransport> transport_;
    HttpSecurityPolicy policy_;
};

}  // namespace hagemi::provider_http
