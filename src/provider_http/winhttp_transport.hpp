#pragma once

#include "provider_http_transport.hpp"

#include <chrono>
#include <limits>
#include <memory>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#endif

namespace hagemi::provider_http {

// Synchronous WinHTTP transport adapter.
// Defaults to disabled (fail-closed) because synchronous WinHttpSendRequest /
// WinHttpReceiveResponse apply per-phase timeouts rather than a guaranteed
// real-time total wall-clock abort. Real live cancellation requires async
// WinHTTP callbacks and is intentionally NOT claimed here.
class WinHttpTransport final : public IHttpTransport {
public:
    explicit WinHttpTransport(bool allow_live_backend = false) noexcept
        : allow_live_backend_(allow_live_backend && kLiveBackendReviewed) {}
    ~WinHttpTransport() override = default;

    WinHttpTransport(const WinHttpTransport&) = delete;
    WinHttpTransport& operator=(const WinHttpTransport&) = delete;

    bool live_backend_enabled() const noexcept { return allow_live_backend_; }

    HttpResponse execute(const ValidatedHttpRequest& req,
                         const CancelToken& cancel) override {
        HttpResponse resp;

        // Fail closed before any platform/network call.
        if (!allow_live_backend_) {
            resp.set_error(HttpError::DisabledByDefault);
            return resp;
        }

        // Defense-in-depth re-verification of every contract invariant.
        if (!req.is_verified() ||
            !host_matches_canonical(req.host(), req.canonical_host()) ||
            !is_allowed_host_string(req.canonical_host()) ||
            req.port() != 443U ||
            req.method() != HttpMethod::Post) {
            resp.set_error(HttpError::InvalidHost);
            return resp;
        }

        if (validate_path_for_host(req.host(), req.path(), kHardMaxPathBytes) != HttpError::None) {
            resp.set_error(HttpError::InvalidPath);
            return resp;
        }

        if (req.timeout_ms() < kHardMinTimeoutMs ||
            req.timeout_ms() > kHardMaxTimeoutMs ||
            req.body().size() > kHardMaxRequestBytes ||
            req.max_response_bytes() == 0U ||
            req.max_response_bytes() > kHardMaxResponseBytes ||
            static_cast<std::uint64_t>(req.timeout_ms()) >
                static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            resp.set_error(HttpError::InvalidState);
            return resp;
        }

        if (cancel.is_cancelled()) {
            resp.set_error(HttpError::Cancelled);
            return resp;
        }

        if (std::chrono::steady_clock::now() >= req.deadline()) {
            resp.set_error(HttpError::Timeout);
            return resp;
        }

#ifndef _WIN32
        resp.set_error(HttpError::UnsupportedPlatform);
        return resp;
#else
        struct UniqueHInternet {
            HINTERNET h = nullptr;
            explicit UniqueHInternet(HINTERNET handle = nullptr) noexcept : h(handle) {}
            ~UniqueHInternet() noexcept {
                if (h != nullptr) {
                    WinHttpCloseHandle(h);
                }
            }
            UniqueHInternet(const UniqueHInternet&) = delete;
            UniqueHInternet& operator=(const UniqueHInternet&) = delete;
            explicit operator bool() const noexcept { return h != nullptr; }
        };

        auto wipe_wstring = [](std::wstring& ws) noexcept {
            if (!ws.empty()) {
                volatile wchar_t* p = &ws[0];
                for (std::size_t i = 0; i < ws.size(); ++i) {
                    p[i] = L'\0';
                }
                ws.clear();
                // No allocation or shrinking in a credential cleanup.
            }
        };

        auto to_wide = [](const std::string& utf8) -> std::wstring {
            if (utf8.empty()) {
                return {};
            }
            const int len = MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
            if (len <= 0) {
                return {};
            }
            std::wstring ws(static_cast<std::size_t>(len), L'\0');
            MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), &ws[0], len);
            return ws;
        };

        UniqueHInternet session(WinHttpOpen(
            L"HagemiIME-ProviderHttp/1.0",
            WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
        if (!session) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        const int tmo = static_cast<int>(req.timeout_ms());
        if (!WinHttpSetTimeouts(session.h, tmo, tmo, tmo, tmo)) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(session.h,
                              WINHTTP_OPTION_REDIRECT_POLICY,
                              &redirect_policy,
                              sizeof(redirect_policy))) {
            resp.set_error(HttpError::RedirectForbidden);
            return resp;
        }

        std::wstring whost = to_wide(req.canonical_host());
        UniqueHInternet connect(
            WinHttpConnect(session.h, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connect) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        std::wstring wpath = to_wide(req.path());
        UniqueHInternet request(WinHttpOpenRequest(
            connect.h,
            L"POST",
            wpath.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE));
        if (!request) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        DWORD disable_flags =
            WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(request.h,
                              WINHTTP_OPTION_DISABLE_FEATURE,
                              &disable_flags,
                              sizeof(disable_flags))) {
            resp.set_error(HttpError::RedirectForbidden);
            return resp;
        }

        // Strict TLS certificate verification: never set SECURITY_FLAG_IGNORE_* flags.

        std::wstring wheaders;
        struct WideWiper {
            std::wstring& s;
            decltype(wipe_wstring)& fn;
            ~WideWiper() noexcept { fn(s); }
        } header_wiper{wheaders, wipe_wstring};

        std::wstring wkey = to_wide(req.ephemeral_api_key());
        WideWiper key_wiper{wkey, wipe_wstring};

        if (req.host() == ProviderHost::OpenAi) {
            wheaders.append(L"Authorization: Bearer ");
            wheaders.append(wkey);
            wheaders.append(L"\r\n");
        } else {
            wheaders.append(L"x-goog-api-key: ");
            wheaders.append(wkey);
            wheaders.append(L"\r\n");
        }
        wipe_wstring(wkey);

        for (const auto& h : req.headers()) {
            wheaders.append(to_wide(h.name));
            wheaders.append(L": ");
            wheaders.append(to_wide(h.value));
            wheaders.append(L"\r\n");
        }

        if (cancel.is_cancelled()) {
            resp.set_error(HttpError::Cancelled);
            return resp;
        }
        if (std::chrono::steady_clock::now() >= req.deadline()) {
            resp.set_error(HttpError::Timeout);
            return resp;
        }

        LPVOID body_ptr = req.body().empty()
                              ? WINHTTP_NO_REQUEST_DATA
                              : const_cast<char*>(req.body().data());
        const DWORD body_len = static_cast<DWORD>(req.body().size());
        const BOOL sent = WinHttpSendRequest(
            request.h,
            wheaders.c_str(),
            static_cast<DWORD>(wheaders.size()),
            body_ptr,
            body_len,
            body_len,
            0);
        wipe_wstring(wheaders);

        if (!sent) {
            const DWORD err = GetLastError();
            resp.set_error(err == ERROR_WINHTTP_TIMEOUT ? HttpError::Timeout
                                                        : HttpError::NetworkError);
            return resp;
        }

        if (cancel.is_cancelled()) {
            resp.set_error(HttpError::Cancelled);
            return resp;
        }
        if (std::chrono::steady_clock::now() >= req.deadline()) {
            resp.set_error(HttpError::Timeout);
            return resp;
        }

        if (!WinHttpReceiveResponse(request.h, nullptr)) {
            const DWORD err = GetLastError();
            resp.set_error(err == ERROR_WINHTTP_TIMEOUT ? HttpError::Timeout
                                                        : HttpError::NetworkError);
            return resp;
        }

        DWORD status_code = 0;
        DWORD status_size = sizeof(status_code);
        if (!WinHttpQueryHeaders(
                request.h,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &status_code,
                &status_size,
                WINHTTP_NO_HEADER_INDEX)) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }
        resp.http_status = static_cast<int>(status_code);

        if (status_code >= 300U && status_code < 400U) {
            resp.set_error(HttpError::RedirectForbidden);
            return resp;
        }

        if (status_code < 200U || status_code >= 300U) {
            resp.set_error(HttpError::HttpStatusError);
            return resp;
        }

        std::string buffer;
        for (;;) {
            if (cancel.is_cancelled()) {
                resp.set_error(HttpError::Cancelled);
                return resp;
            }
            if (std::chrono::steady_clock::now() >= req.deadline()) {
                resp.set_error(HttpError::Timeout);
                return resp;
            }

            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request.h, &avail)) {
                const DWORD err = GetLastError();
                resp.set_error(err == ERROR_WINHTTP_TIMEOUT ? HttpError::Timeout
                                                            : HttpError::NetworkError);
                return resp;
            }
            if (avail == 0) {
                break;
            }
            if (avail > req.max_response_bytes() ||
                buffer.size() > req.max_response_bytes() - avail) {
                resp.bytes_received = buffer.size() + avail;
                resp.set_error(HttpError::ResponseTooLarge);
                return resp;
            }

            const std::size_t old_size = buffer.size();
            buffer.resize(old_size + avail);
            DWORD read = 0;
            if (!WinHttpReadData(request.h, &buffer[old_size], avail, &read)) {
                const DWORD err = GetLastError();
                resp.set_error(err == ERROR_WINHTTP_TIMEOUT ? HttpError::Timeout
                                                            : HttpError::NetworkError);
                return resp;
            }
            buffer.resize(old_size + read);
        }

        resp.bytes_received = buffer.size();
        resp.body = std::move(buffer);
        resp.error = HttpError::None;
        resp.error_category = error_to_string(HttpError::None);
        return resp;
#endif
    }

private:
    // An explicit runtime flag cannot authorize an unreviewed synchronous
    // transport. Future reviewed async deadline/cancel implementation must
    // deliberately revise this compile-time capability.
    static constexpr bool kLiveBackendReviewed = false;
    bool allow_live_backend_ = false;
};

inline ProviderHttpClient make_disabled_winhttp_client() {
    return ProviderHttpClient(std::make_shared<WinHttpTransport>(false), HttpSecurityPolicy{});
}

}  // namespace hagemi::provider_http
