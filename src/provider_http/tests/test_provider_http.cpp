#include "provider_http_transport.hpp"
#include "winhttp_transport.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>

using namespace hagemi::provider_http;

#define REQUIRE(cond)                                                                 \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::fprintf(stderr, "REQUIRE failed at %s:%d: %s\n", __FILE__, __LINE__, \
                         #cond);                                                      \
            std::exit(1);                                                             \
        }                                                                             \
    } while (0)

// Compile-time ownership / unforgeability guarantees.
static_assert(!std::is_copy_constructible_v<HttpRequest>);
static_assert(!std::is_copy_assignable_v<HttpRequest>);
static_assert(!std::is_default_constructible_v<ValidatedHttpRequest>);
static_assert(!std::is_copy_constructible_v<ValidatedHttpRequest>);
static_assert(!std::is_copy_assignable_v<ValidatedHttpRequest>);
static_assert(!std::is_copy_constructible_v<CancelToken>);

namespace {

class FakeTransport final : public IHttpTransport {
public:
    using Handler = std::function<HttpResponse(const ValidatedHttpRequest&, const CancelToken&)>;

    explicit FakeTransport(Handler handler = {}) : handler_(std::move(handler)) {}

    HttpResponse execute(const ValidatedHttpRequest& req,
                         const CancelToken& cancel) override {
        ++calls;
        REQUIRE(req.is_verified());
        last_host = req.canonical_host();
        last_path = req.path();
        saw_non_empty_key = !req.ephemeral_api_key().empty();
        if (handler_) {
            return handler_(req, cancel);
        }
        HttpResponse r;
        r.http_status = 200;
        r.body = R"({"ok":true})";
        r.bytes_received = r.body.size();
        return r;
    }

    int calls = 0;
    std::string last_host;
    std::string last_path;
    bool saw_non_empty_key = false;

private:
    Handler handler_;
};

HttpSecurityPolicy enabled_policy() {
    HttpSecurityPolicy p;
    p.enabled = true;
    p.allow_redirects = false;
    p.allow_custom_proxy = false;
    p.relax_tls_verification = false;
    p.limits.max_request_bytes = 128U;
    p.limits.max_response_bytes = 64U;
    p.limits.min_timeout_ms = 50U;
    p.limits.max_timeout_ms = 5000U;
    p.limits.default_timeout_ms = 500U;
    return p;
}

HttpRequest base_request(ProviderHost host = ProviderHost::OpenAi) {
    HttpRequest r;
    r.host = host;
    r.scheme = "https";
    r.port = 443U;
    r.method = HttpMethod::Post;
    r.path = (host == ProviderHost::OpenAi)
                 ? "/v1/responses"
                 : "/v1beta/models/gemini-2.5-flash:generateContent";
    r.headers.push_back({"Content-Type", "application/json"});
    r.body = R"({"ping":1})";
    r.timeout_ms = 500U;
    r.ephemeral_api_key = "ephemeral-test-secret-012345";
    return r;
}

void test_default_disabled_fail_closed() {
    auto fake = std::make_shared<FakeTransport>();
    ProviderHttpClient client(fake);
    REQUIRE(!client.is_enabled());

    auto req = base_request();
    const auto resp = client.send(req);
    REQUIRE(resp.error == HttpError::DisabledByDefault);
    REQUIRE(resp.error_category == "DisabledByDefault");
    REQUIRE(resp.body.empty());
    REQUIRE(fake->calls == 0);
    REQUIRE(req.ephemeral_api_key.empty());

    auto win_client = make_disabled_winhttp_client();
    REQUIRE(!win_client.is_enabled());
    auto req2 = base_request();
    REQUIRE(win_client.send(req2).error == HttpError::DisabledByDefault);
}

void test_policy_and_hard_limits_validation() {
    auto fake = std::make_shared<FakeTransport>();

    {
        auto p = enabled_policy();
        p.allow_redirects = true;
        ProviderHttpClient c(fake, p);
        auto req = base_request();
        REQUIRE(c.send(req).error == HttpError::RedirectForbidden);
    }
    {
        auto p = enabled_policy();
        p.allow_custom_proxy = true;
        ProviderHttpClient c(fake, p);
        auto req = base_request();
        REQUIRE(c.send(req).error == HttpError::CustomProxyForbidden);
    }
    {
        auto p = enabled_policy();
        p.relax_tls_verification = true;
        ProviderHttpClient c(fake, p);
        auto req = base_request();
        REQUIRE(c.send(req).error == HttpError::TlsRelaxationForbidden);
    }
    // Hard limit overflow rejection
    {
        auto p = enabled_policy();
        p.limits.max_timeout_ms = std::numeric_limits<std::uint32_t>::max();
        ProviderHttpClient c(fake, p);
        REQUIRE(!c.is_enabled());
        auto req = base_request();
        REQUIRE(c.send(req).error == HttpError::InvalidState);
    }
    {
        auto p = enabled_policy();
        p.limits.max_response_bytes = std::numeric_limits<std::size_t>::max();
        ProviderHttpClient c(fake, p);
        REQUIRE(!c.is_enabled());
        auto req = base_request();
        REQUIRE(c.send(req).error == HttpError::InvalidState);
    }
    // UINT32_MAX timeout and SIZE_MAX max_response_bytes on request
    {
        ProviderHttpClient c(fake, enabled_policy());
        auto req = base_request();
        req.timeout_ms = std::numeric_limits<std::uint32_t>::max();
        REQUIRE(c.send(req).error == HttpError::InvalidTimeout);
    }
    {
        ProviderHttpClient c(fake, enabled_policy());
        auto req = base_request();
        req.max_response_bytes = std::numeric_limits<std::size_t>::max();
        REQUIRE(c.send(req).error == HttpError::ResponseTooLarge);
    }
    REQUIRE(fake->calls == 0);
}

void test_method_path_and_header_regressions() {
    auto fake = std::make_shared<FakeTransport>();
    ProviderHttpClient client(fake, enabled_policy());

    // Valid OpenAI routes
    for (const char* ok_path : {"/v1/responses", "/v1/chat/completions"}) {
        auto req = base_request(ProviderHost::OpenAi);
        req.path = ok_path;
        REQUIRE(client.send(req).ok());
        REQUIRE(fake->last_host == "api.openai.com");
        REQUIRE(fake->last_path == ok_path);
        REQUIRE(req.ephemeral_api_key.empty());
    }
    // Valid Gemini route with Accept header
    {
        auto req = base_request(ProviderHost::Gemini);
        req.headers.push_back({"Accept", "application/json"});
        REQUIRE(client.send(req).ok());
        REQUIRE(fake->last_host == "generativelanguage.googleapis.com");
    }

    // Invalid method (GET and invalid enum value)
    {
        auto req = base_request();
        req.method = HttpMethod::Get;
        REQUIRE(client.send(req).error == HttpError::InvalidMethod);
    }
    {
        auto req = base_request();
        req.method = static_cast<HttpMethod>(99);
        REQUIRE(client.send(req).error == HttpError::InvalidMethod);
    }

    // QA counterexamples: OpenAI invalid paths / query / fragment / percent-encoding
    for (const char* bad_path : {
             "/v1/files?key=fixture",
             "/v1/responses?foo=bar",
             "/v1/responses#frag",
             "/v1/%72esponses",
             "/v1/models",
             "/v1/../v1/responses",
             "/v1/chat/completions/",
             "https://api.openai.com/v1/responses"}) {
        auto req = base_request(ProviderHost::OpenAi);
        req.path = bad_path;
        REQUIRE(client.send(req).error == HttpError::InvalidPath);
    }

    // Gemini invalid paths
    for (const char* bad_path : {
             "/v1beta/models/:generateContent",
             "/v1beta/models/a/b:generateContent",
             "/v1beta/models/gemini-2.5-flash:generateContent?key=x",
             "/v1beta/models/.hidden:generateContent",
             "/v1beta/models/gemini..flash:generateContent",
             "/v1beta/models/gemini%2dflash:generateContent",
             "/v1/responses"}) {
        auto req = base_request(ProviderHost::Gemini);
        req.path = bad_path;
        REQUIRE(client.send(req).error == HttpError::InvalidPath);
    }

    // QA counterexample: Cookie header rejected
    {
        auto req = base_request();
        req.headers.push_back({"Cookie", "session=abc"});
        REQUIRE(client.send(req).error == HttpError::InvalidHeader);
    }
    // QA counterexample: duplicate Content-Type (case-insensitive) rejected
    {
        auto req = base_request();
        req.headers.push_back({"content-type", "application/json"});
        REQUIRE(client.send(req).error == HttpError::InvalidHeader);
    }
    // Wrong Content-Type / Accept value rejected
    {
        auto req = base_request();
        req.headers.clear();
        req.headers.push_back({"Content-Type", "text/plain"});
        REQUIRE(client.send(req).error == HttpError::InvalidHeader);
    }
    {
        auto req = base_request();
        req.headers.push_back({"Accept", "*/*"});
        REQUIRE(client.send(req).error == HttpError::InvalidHeader);
    }
    // Forbidden smuggling headers rejected
    for (const char* bad_hdr : {
             "Host",
             "Authorization",
             "x-goog-api-key",
             "Proxy-Authorization",
             "Content-Length",
             "Transfer-Encoding",
             "X-Custom"}) {
        auto req = base_request();
        req.headers.clear();
        req.headers.push_back({bad_hdr, "application/json"});
        REQUIRE(client.send(req).error == HttpError::InvalidHeader);
    }
    // CRLF injection in header value rejected
    {
        auto req = base_request();
        req.headers.clear();
        req.headers.push_back({"Content-Type", "application/json\r\nCookie: a=b"});
        REQUIRE(client.send(req).error == HttpError::InvalidHeader);
    }

    REQUIRE(fake->calls == 3);
}

void test_cancel_monotonic_and_timeout() {
    // Pre-cancelled
    {
        auto fake = std::make_shared<FakeTransport>();
        ProviderHttpClient client(fake, enabled_policy());
        CancelToken tok;
        tok.cancel();
        REQUIRE(tok.is_cancelled());
        auto req = base_request();
        REQUIRE(client.send(req, tok).error == HttpError::Cancelled);
        REQUIRE(fake->calls == 0);
    }
    // Cancelled during execute stays cancelled
    {
        auto fake = std::make_shared<FakeTransport>(
            [](const ValidatedHttpRequest&, const CancelToken& tok) {
                const_cast<CancelToken&>(tok).cancel();
                HttpResponse r;
                r.http_status = 200;
                r.body = "should_be_cleared";
                return r;
            });
        ProviderHttpClient client(fake, enabled_policy());
        CancelToken tok;
        auto req = base_request();
        const auto resp = client.send(req, tok);
        REQUIRE(resp.error == HttpError::Cancelled);
        REQUIRE(resp.body.empty());
        REQUIRE(resp.error_category == "Cancelled");
    }
    // Deadline exceeded
    {
        auto fake = std::make_shared<FakeTransport>(
            [](const ValidatedHttpRequest&, const CancelToken&) {
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                HttpResponse r;
                r.http_status = 200;
                r.body = "late";
                return r;
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        req.timeout_ms = 50U;
        const auto resp = client.send(req);
        REQUIRE(resp.error == HttpError::Timeout);
        REQUIRE(resp.body.empty());
        REQUIRE(resp.error_category == "Timeout");
    }
}

void test_response_limit_and_error_sanitization() {
    // Exact limit succeeds
    {
        auto fake = std::make_shared<FakeTransport>(
            [](const ValidatedHttpRequest&, const CancelToken&) {
                HttpResponse r;
                r.http_status = 200;
                r.body.assign(64U, 'x');
                r.bytes_received = r.body.size();
                return r;
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        const auto resp = client.send(req);
        REQUIRE(resp.ok());
        REQUIRE(resp.body.size() == 64U);
    }
    // Over limit rejected and body cleared
    {
        auto fake = std::make_shared<FakeTransport>(
            [](const ValidatedHttpRequest&, const CancelToken&) {
                HttpResponse r;
                r.http_status = 200;
                r.body.assign(65U, 'x');
                r.bytes_received = r.body.size();
                return r;
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        const auto resp = client.send(req);
        REQUIRE(resp.error == HttpError::ResponseTooLarge);
        REQUIRE(resp.body.empty());
    }
    // 3xx redirect forbidden and body cleared
    for (int st : {301, 302, 307, 308}) {
        auto fake = std::make_shared<FakeTransport>(
            [st](const ValidatedHttpRequest&, const CancelToken&) {
                HttpResponse r;
                r.http_status = st;
                r.body = "secret-redirect-body";
                r.error_category = "free_form_detail_should_not_survive";
                return r;
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        const auto resp = client.send(req);
        REQUIRE(resp.error == HttpError::RedirectForbidden);
        REQUIRE(resp.http_status == st);
        REQUIRE(resp.body.empty());
        REQUIRE(resp.error_category == "RedirectForbidden");
    }
    // 4xx/5xx error clears body and replaces free-form detail with fixed category
    for (int st : {400, 401, 429, 500}) {
        auto fake = std::make_shared<FakeTransport>(
            [st](const ValidatedHttpRequest&, const CancelToken&) {
                HttpResponse r;
                r.http_status = st;
                r.body = R"({"error":"leaky_server_body"})";
                r.error_category = "untrusted_detail";
                return r;
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        const auto resp = client.send(req);
        REQUIRE(resp.error == HttpError::HttpStatusError);
        REQUIRE(resp.http_status == st);
        REQUIRE(resp.body.empty());
        REQUIRE(resp.error_category == "HttpStatusError");
    }
}

void test_exceptions_and_redacted_summary() {
    // Debug summary must NOT echo arbitrary scheme or host_override or credentials
    {
        auto req = base_request();
        req.scheme = "http+evil://injected";
        req.host_override = "evil.example.com";
        const auto summary = req.debug_redacted_summary();
        REQUIRE(summary.find("http+evil") == std::string::npos);
        REQUIRE(summary.find("evil.example.com") == std::string::npos);
        REQUIRE(summary.find("ephemeral-test-secret-012345") == std::string::npos);
        REQUIRE(summary.find("scheme=invalid") != std::string::npos);
        REQUIRE(summary.find("host=override_rejected") != std::string::npos);
        REQUIRE(summary.find("api_key=<redacted>") != std::string::npos);
    }

    // Transport exception caught safely with fixed error_category
    {
        auto fake = std::make_shared<FakeTransport>(
            [](const ValidatedHttpRequest&, const CancelToken&) -> HttpResponse {
                throw std::runtime_error("ephemeral-test-secret-012345");
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        const auto resp = client.send(req);
        REQUIRE(resp.error == HttpError::TransportException);
        REQUIRE(resp.error_category == "TransportException");
        REQUIRE(resp.body.empty());
        REQUIRE(req.ephemeral_api_key.empty());
    }
    // Unknown exception
    {
        auto fake = std::make_shared<FakeTransport>(
            [](const ValidatedHttpRequest&, const CancelToken&) -> HttpResponse {
                throw 42;
            });
        ProviderHttpClient client(fake, enabled_policy());
        auto req = base_request();
        REQUIRE(client.send(req).error == HttpError::TransportException);
    }
}

void test_winhttp_disabled_by_default_and_non_windows_stub() {
    // Disabled by default even when policy is enabled
    {
        ProviderHttpClient client(std::make_shared<WinHttpTransport>(false), enabled_policy());
        auto req = base_request();
        REQUIRE(client.send(req).error == HttpError::DisabledByDefault);
    }
    // Even explicitly enabled cannot activate the unreviewed synchronous backend.
    {
        auto transport=std::make_shared<WinHttpTransport>(true);
        REQUIRE(!transport->live_backend_enabled());
        ProviderHttpClient client(transport, enabled_policy());
        auto req = base_request();
        REQUIRE(client.send(req).error == HttpError::DisabledByDefault);
        REQUIRE(req.ephemeral_api_key.empty());
    }
    {
        auto fake=std::make_shared<FakeTransport>();
        ProviderHttpClient client(fake,enabled_policy());
        auto req=base_request();
        req.headers.clear();
        REQUIRE(client.send(req).error==HttpError::InvalidHeader && fake->calls==0);
        req=base_request();
        req.body.clear();
        REQUIRE(client.send(req).error==HttpError::InvalidState && fake->calls==0);
    }
    {
        auto fake=std::make_shared<FakeTransport>([](const ValidatedHttpRequest&,const CancelToken&) {
            HttpResponse r; r.http_status=200; r.body="fixture"; r.bytes_received=1; return r;
        });
        ProviderHttpClient client(fake,enabled_policy());
        auto req=base_request();
        auto r=client.send(req);
        REQUIRE(r.error==HttpError::InvalidState && r.body.empty() && req.ephemeral_api_key.empty());
    }
}

}  // namespace

int main() {
    test_default_disabled_fail_closed();
    test_policy_and_hard_limits_validation();
    test_method_path_and_header_regressions();
    test_cancel_monotonic_and_timeout();
    test_response_limit_and_error_sanitization();
    test_exceptions_and_redacted_summary();
    test_winhttp_disabled_by_default_and_non_windows_stub();
    std::printf("test_provider_http: ALL CHECKS PASSED (Release-safe REQUIRE)\n");
    return 0;
}
