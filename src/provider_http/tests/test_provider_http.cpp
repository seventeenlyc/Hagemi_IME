#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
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
static_assert(std::is_nothrow_move_constructible_v<HttpRequest>);
static_assert(std::is_nothrow_move_assignable_v<HttpRequest>);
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
    // Even explicitly enabled cannot activate the not-yet-authorized live backend.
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

void test_one_shot_request_body_cleanup() {
    const auto check_after = [](const HttpRequest& req) {
        REQUIRE(req.body.empty());
        REQUIRE(req.ephemeral_api_key.empty());
    };
    auto fake = std::make_shared<FakeTransport>(
        [](const ValidatedHttpRequest& req, const CancelToken&) {
            REQUIRE(req.body() == R"({"synthetic_audio":"test-only"})");
            REQUIRE(!req.ephemeral_api_key().empty());
            HttpResponse r;
            r.http_status=200;
            r.body="synthetic result";
            return r;
        });
    ProviderHttpClient enabled(fake, enabled_policy());
    auto req = base_request(ProviderHost::Gemini);
    req.body=R"({"synthetic_audio":"test-only"})";
    REQUIRE(enabled.send(req).ok());
    check_after(req);
    REQUIRE(fake->calls==1);
    // A newly filled key cannot retry an already consumed body.
    req.ephemeral_api_key="new-fixture-key";
    REQUIRE(enabled.send(req).error==HttpError::InvalidState);
    check_after(req);
    REQUIRE(fake->calls==1);
    req=base_request();
    CancelToken cancelled; cancelled.cancel();
    REQUIRE(enabled.send(req,cancelled).error==HttpError::Cancelled);
    check_after(req);
    req=base_request();
    ProviderHttpClient disabled(fake);
    REQUIRE(disabled.send(req).error==HttpError::DisabledByDefault);
    check_after(req);
    auto throwing=std::make_shared<FakeTransport>(
        [](const ValidatedHttpRequest&,const CancelToken&)->HttpResponse { throw 1; });
    ProviderHttpClient exception_client(throwing,enabled_policy());
    req=base_request();
    REQUIRE(exception_client.send(req).error==HttpError::TransportException);
    check_after(req);

    auto source=base_request();
    source.body="tiny";
    auto moved=std::move(source);
    check_after(source);
    REQUIRE(moved.body=="tiny");
    auto target=base_request();
    target=std::move(moved);
    check_after(moved);
    REQUIRE(target.body=="tiny");
    target.wipe_payload();
    check_after(target);
    auto long_source=base_request();
    long_source.body=std::string(8192,'b');
    long_source.ephemeral_api_key=std::string(300,'k');
    auto long_moved=std::move(long_source);
    check_after(long_source);
    REQUIRE(long_moved.body==std::string(8192,'b'));
    REQUIRE(long_moved.ephemeral_api_key==std::string(300,'k'));
    auto occupied=base_request();
    occupied.body=std::string(4096,'o');
    occupied.ephemeral_api_key=std::string(128,'j');
    occupied=std::move(long_moved);
    check_after(long_moved);
    REQUIRE(occupied.body==std::string(8192,'b'));
    REQUIRE(occupied.ephemeral_api_key==std::string(300,'k'));
    occupied.wipe_payload();
    check_after(occupied);
}

void test_async_mailbox() {
    using namespace std::chrono;
    using namespace hagemi::provider_http::detail;
    CancelToken token;
    {
        AsyncHttpWait wait;
        wait.complete({AsyncStage::Send, HttpError::None, 0});
        REQUIRE(wait.wait(AsyncStage::Send, token, steady_clock::now()+seconds(1)).error == HttpError::None);
        wait.complete({AsyncStage::Headers, HttpError::None, 0});
        REQUIRE(wait.wait(AsyncStage::Read, token, steady_clock::now()+seconds(1)).error == HttpError::InvalidState);
        wait.complete({AsyncStage::Read, HttpError::None, 1});
        wait.complete({AsyncStage::Read, HttpError::None, 2});
        REQUIRE(wait.wait(AsyncStage::Read, token, steady_clock::now()+seconds(1)).error == HttpError::InvalidState);
    }
    {
        AsyncHttpWait wait;
        const auto start = steady_clock::now();
        REQUIRE(wait.wait(AsyncStage::Send, token, start+milliseconds(50)).error == HttpError::Timeout);
        REQUIRE(steady_clock::now() - start < seconds(1));
        wait.complete({AsyncStage::Send, HttpError::None, 0});
        REQUIRE(wait.wait(AsyncStage::Send, token, start).error == HttpError::Timeout);
    }
    {
        AsyncHttpWait wait;
        CancelToken cancelled;
        std::thread trigger([&] { std::this_thread::sleep_for(milliseconds(30)); cancelled.cancel(); });
        const auto started = steady_clock::now();
        auto result = wait.wait(AsyncStage::Read, cancelled, started+seconds(2));
        trigger.join();
        REQUIRE(result.error == HttpError::Cancelled);
        REQUIRE(steady_clock::now() - started < seconds(1));
        wait.complete({AsyncStage::Read, HttpError::None, 0});
        REQUIRE(wait.wait(AsyncStage::Read, cancelled, started+seconds(2)).error == HttpError::Cancelled);
    }
}

#ifdef _WIN32
// Local-only, throwaway IPv4 socket. Real WinHTTP callbacks and handle
// teardown are exercised without DNS, real credentials, TLS relaxation,
// services, user input, or a production host override.
class LoopbackPeer {
public:
    explicit LoopbackPeer(std::string reply, bool stall)
        : response_(std::move(reply)), stall_(stall) {
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        REQUIRE(listener_ != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        REQUIRE(listen(listener_, 1) == 0);
        int len = sizeof(addr);
        REQUIRE(getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port = ntohs(addr.sin_port);
        thread_ = std::thread([this] { serve(); });
    }
    ~LoopbackPeer() {
        stop_.store(true);
        thread_.join();
        closesocket(listener_);
    }
    unsigned short port = 0;
    std::atomic<bool> response_sent{false};
private:
    void serve() {
        auto accept_limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool readable = false;
        while (!stop_.load() && std::chrono::steady_clock::now() < accept_limit) {
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(listener_, &ready);
            timeval timeout{0, 50000};
            const int selected = select(0, &ready, nullptr, nullptr, &timeout);
            if (selected == 1) { readable = true; break; }
            if (selected < 0) return;
        }
        if (!readable) return;
        SOCKET client = accept(listener_, nullptr, nullptr);
        if (client == INVALID_SOCKET) return;
        DWORD limit = 3000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&limit), sizeof(limit));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&limit), sizeof(limit));
        std::string received;
        char buf[1024];
        bool complete = false;
        while (received.size() < 16384) {
            int n = recv(client, buf, sizeof(buf), 0);
            if (n <= 0) break;
            received.append(buf, static_cast<std::size_t>(n));
            auto end = received.find("\r\n\r\n");
            if (end != std::string::npos && received.size() >= end + 6) {
                complete = true;
                break;
            }
        }
        std::size_t sent = 0;
        if (complete) {
            while (sent < response_.size()) {
                int n = send(client, response_.data()+sent, static_cast<int>(response_.size()-sent), 0);
                if (n <= 0) break;
                sent += static_cast<std::size_t>(n);
            }
            response_sent.store(sent == response_.size());
            if (stall_) {
                auto limit_at = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (!stop_.load() && std::chrono::steady_clock::now() < limit_at)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        shutdown(client, SD_BOTH);
        closesocket(client);
    }
    SOCKET listener_ = INVALID_SOCKET;
    std::string response_;
    bool stall_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

template <class Calls = hagemi::provider_http::detail::NativeAsyncHttpCalls>
HttpResponse exchange_loopback(unsigned short port, std::size_t max_bytes,
                               const CancelToken& cancel,
                               std::chrono::milliseconds budget,
                               const Calls& calls = Calls{}) {
    using namespace hagemi::provider_http::detail;
    const auto deadline = std::chrono::steady_clock::now() + budget;
    WinHttpHandle session(WinHttpOpen(L"HagemiSyntheticTest", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    REQUIRE(session);
    REQUIRE(WinHttpSetTimeouts(session.h, 5000, 5000, 5000, 5000));
    WinHttpHandle conn(WinHttpConnect(session.h, L"127.0.0.1", port, 0));
    REQUIRE(conn);
    WinHttpHandle req(WinHttpOpenRequest(conn.h, L"POST", L"/synthetic", nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    REQUIRE(req);
    DWORD flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    REQUIRE(WinHttpSetOption(req.h, WINHTTP_OPTION_DISABLE_FEATURE, &flags, sizeof(flags)));
    auto state = AsyncWinHttpState::create();
    REQUIRE(state);
    state->headers = L"Content-Type: application/json\r\n";
    state->upload = "{}";
    return run_async_exchange(req.h, state, max_bytes, cancel, deadline, calls);
}

// Faults injected only at the synchronous API return boundary. All actual
// context registration and handle-closing callbacks remain from WinHTTP.
struct CancelAfterRegistration : hagemi::provider_http::detail::NativeAsyncHttpCalls {
    explicit CancelAfterRegistration(CancelToken& target) : token(target) {}
    CancelToken& token;
    void after_callback_registered() const noexcept { token.cancel(); }
    BOOL send(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD_PTR) const noexcept {
        REQUIRE(false); // no send may start after the cancellation check
        return FALSE;
    }
};
struct RejectSend : hagemi::provider_http::detail::NativeAsyncHttpCalls {
    mutable unsigned send_calls = 0;
    BOOL send(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD_PTR) const noexcept {
        ++send_calls;
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    BOOL receive(HINTERNET) const noexcept { REQUIRE(false); return FALSE; }
};
struct RejectReceive : hagemi::provider_http::detail::NativeAsyncHttpCalls {
    mutable unsigned send_calls = 0;
    mutable unsigned receive_calls = 0;
    BOOL send(HINTERNET request, LPCWSTR, DWORD, LPVOID, DWORD, DWORD_PTR context) const noexcept {
        ++send_calls;
        // Deterministic inline send-complete notification for this failure
        // injection only. The real loopback success/stall cases above exercise
        // OS-issued send/receive completion. Do not depend on server timing to
        // reach a synthetic immediate ReceiveResponse rejection.
        hagemi::provider_http::detail::async_http_callback(
            request, context, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, nullptr, 0);
        return TRUE;
    }
    BOOL receive(HINTERNET) const noexcept {
        ++receive_calls;
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
};
void require_callbacks_drained() {
    using namespace std::chrono;
    using hagemi::provider_http::detail::AsyncWinHttpState;
    auto deadline = steady_clock::now()+seconds(4);
    while (AsyncWinHttpState::outstanding_count() != 0 && steady_clock::now()<deadline)
        std::this_thread::sleep_for(milliseconds(5));
    REQUIRE(AsyncWinHttpState::outstanding_count() == 0);
}

void test_winhttp_failure_cleanup() {
    using namespace std::chrono;
    using hagemi::provider_http::detail::WinHttpHandle;
    require_callbacks_drained();
    auto close_failures = WinHttpHandle::close_failure_count();
    {
        CancelToken token;
        const CancelAfterRegistration hook(token);
        // Connect only creates a handle; neither case opens a socket.
        auto r = exchange_loopback(1, 16, token, seconds(4), hook);
        REQUIRE(r.error == HttpError::Cancelled && r.body.empty());
        require_callbacks_drained();
    }
    {
        CancelToken token;
        const RejectSend hook;
        auto r = exchange_loopback(1, 16, token, seconds(4), hook);
        REQUIRE(hook.send_calls == 1);
        REQUIRE(r.error == HttpError::NetworkError && r.body.empty());
        require_callbacks_drained();
    }
    {
        CancelToken token;
        const RejectReceive hook;
        auto r = exchange_loopback(1, 16, token, seconds(4), hook);
        REQUIRE(hook.send_calls == 1 && hook.receive_calls == 1);
        REQUIRE(r.error == HttpError::NetworkError && r.body.empty());
        require_callbacks_drained();
    }
    REQUIRE(WinHttpHandle::close_failure_count() == close_failures);
    // A real request with an attached callback owner, but no actual send.
    // When a synthetic close fails, the wrapper must neither retry nor
    // release the callback's last reference. The fixture then performs a
    // real close and proves that the final notification releases the slot.
    {
        using namespace hagemi::provider_http::detail;
        WinHttpHandle session(WinHttpOpen(L"HagemiCloseDiagnosticTest", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
        REQUIRE(session);
        WinHttpHandle conn(WinHttpConnect(session.h, L"127.0.0.1", 1, 0));
        REQUIRE(conn);
        HINTERNET request = WinHttpOpenRequest(conn.h, L"POST", L"/synthetic", nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        REQUIRE(request != nullptr);
        unsigned calls = 0;
        {
            WinHttpHandle holder(request);
            auto state = AsyncWinHttpState::create();
            REQUIRE(state);
            state->headers = L"Content-Type: application/json\r\n";
            state->upload = "{}";
            CancelToken token;
            const CancelAfterRegistration hook(token);
            auto result = run_async_exchange(holder.h, state, 16, token,
                                             steady_clock::now()+seconds(4), hook);
            REQUIRE(result.error == HttpError::Cancelled && result.body.empty());
            holder.close_using([&](HINTERNET actual) noexcept -> BOOL {
                REQUIRE(actual == request);
                ++calls;
                return FALSE;
            });
            REQUIRE(!holder);
            state.reset(); // only WinHTTP's callback ownership may remain
            REQUIRE(AsyncWinHttpState::outstanding_count() == 1);
        }
        REQUIRE(calls == 1 && WinHttpHandle::close_failure_count() == close_failures + 1);
        REQUIRE(AsyncWinHttpState::outstanding_count() == 1);
        // The injected function never invoked WinHttpCloseHandle, so this is
        // the one real OS close, not a production retry of an uncertain close.
        REQUIRE(WinHttpCloseHandle(request));
        require_callbacks_drained();
    }
}

void test_windows_async_loopback() {
    using namespace std::chrono;
    using hagemi::provider_http::detail::AsyncWinHttpState;
    WSADATA data{};
    REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const std::string head = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: ";
    CancelToken token;
    {
        LoopbackPeer peer(head+"4\r\n\r\ntest", false);
        auto response = exchange_loopback(peer.port, 4, token, seconds(4));
        REQUIRE(response.ok() && response.body == "test" && response.bytes_received == 4);
    }
    {
        LoopbackPeer peer(head+"5\r\n\r\nextra", false);
        auto response = exchange_loopback(peer.port, 4, token, seconds(4));
        REQUIRE(response.error == HttpError::ResponseTooLarge && response.body.empty());
    }
    {
        LoopbackPeer peer("HTTP/1.1 302 Found\r\nConnection: close\r\n"
                          "Location: /must-not-follow\r\nContent-Length: 0\r\n\r\n", false);
        auto response = exchange_loopback(peer.port, 16, token, seconds(4));
        REQUIRE(response.error == HttpError::RedirectForbidden && response.body.empty());
    }
    {
        LoopbackPeer peer("", true);
        auto start = steady_clock::now();
        auto response = exchange_loopback(peer.port, 16, token, milliseconds(1000));
        REQUIRE(peer.response_sent.load()); // POST reached the peer; no response headers sent
        REQUIRE(response.error == HttpError::Timeout && response.body.empty());
        const auto elapsed = duration_cast<milliseconds>(steady_clock::now()-start);
        std::printf("WinHTTP stalled loopback setup+exchange+close elapsed_ms=%lld\n",
                    static_cast<long long>(elapsed.count()));
        REQUIRE(elapsed < seconds(3));
    }
    {
        LoopbackPeer peer(head+"8\r\n\r\nxx", true);
        auto start = steady_clock::now();
        auto response = exchange_loopback(peer.port, 16, token, milliseconds(1000));
        REQUIRE(peer.response_sent.load()); // prove actual stalled receive
        REQUIRE(response.error == HttpError::Timeout && response.body.empty());
        const auto elapsed = duration_cast<milliseconds>(steady_clock::now()-start);
        std::printf("WinHTTP stalled loopback setup+exchange+close elapsed_ms=%lld\n",
                    static_cast<long long>(elapsed.count()));
        REQUIRE(elapsed < seconds(3));
    }
    {
        LoopbackPeer peer(head+"8\r\n\r\nxx", true);
        CancelToken cancel;
        std::thread trigger([&] {
            auto limit = steady_clock::now()+seconds(2);
            while (!peer.response_sent.load() && steady_clock::now()<limit)
                std::this_thread::sleep_for(milliseconds(5));
            std::this_thread::sleep_for(milliseconds(30));
            cancel.cancel();
        });
        auto start = steady_clock::now();
        auto response = exchange_loopback(peer.port, 16, cancel, seconds(4));
        auto elapsed = steady_clock::now()-start;
        trigger.join();
        REQUIRE(peer.response_sent.load());
        REQUIRE(response.error == HttpError::Cancelled && response.body.empty());
        std::printf("WinHTTP cancelled loopback setup+exchange+close elapsed_ms=%lld\n",
                    static_cast<long long>(duration_cast<milliseconds>(elapsed).count()));
        REQUIRE(elapsed < seconds(3));
    }
    // All callback-owned buffers must ultimately be released after their
    // request handles close, including cancelled and deadline-aborted reads.
    require_callbacks_drained();
    test_winhttp_failure_cleanup();
    {
        std::vector<std::shared_ptr<AsyncWinHttpState>> held;
        for (unsigned i = 0; i < AsyncWinHttpState::kMaxOutstanding; ++i) {
            auto s = AsyncWinHttpState::create();
            REQUIRE(s);
            held.push_back(std::move(s));
        }
        REQUIRE(!AsyncWinHttpState::create());
        held.clear();
        REQUIRE(AsyncWinHttpState::outstanding_count() == 0);
    }
    REQUIRE(WSACleanup() == 0);
}
#endif

}  // namespace

int main() {
    test_default_disabled_fail_closed();
    test_policy_and_hard_limits_validation();
    test_method_path_and_header_regressions();
    test_cancel_monotonic_and_timeout();
    test_response_limit_and_error_sanitization();
    test_exceptions_and_redacted_summary();
    test_winhttp_disabled_by_default_and_non_windows_stub();
    test_one_shot_request_body_cleanup();
    test_async_mailbox();
#ifdef _WIN32
    test_windows_async_loopback();
#endif
    std::printf("test_provider_http: ALL CHECKS PASSED (Release-safe REQUIRE)\n");
    return 0;
}
