#pragma once

#include "provider_http_transport.hpp"
#include "async_http_wait.hpp"

#include <array>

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

#ifdef _WIN32
namespace detail {

inline HttpError winhttp_error(DWORD error) noexcept {
    return error == ERROR_WINHTTP_TIMEOUT ? HttpError::Timeout : HttpError::NetworkError;
}

inline void wipe_wstring(std::wstring& text) noexcept {
    if (!text.empty()) {
        volatile wchar_t* p = &text[0];
        for (std::size_t i = 0; i < text.size(); ++i) p[i] = L'\0';
        text.clear();
    }
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    explicit WinHttpHandle(HINTERNET handle = nullptr) noexcept : h(handle) {}
    ~WinHttpHandle() noexcept { close_using(WinHttpCloseHandle); }
    // Do not retry a failed close or free callback-owned buffers: the OS may
    // still access them. Count failures without exposing handle, URL or text.
    static std::uint64_t close_failure_count() noexcept {
        return close_failures.load(std::memory_order_relaxed);
    }
    template <class Close>
    void close_using(Close close) noexcept {
        const HINTERNET handle = std::exchange(h, nullptr);
        if (handle && !close(handle)) close_failures.fetch_add(1, std::memory_order_relaxed);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    explicit operator bool() const noexcept { return h != nullptr; }
private:
    inline static std::atomic<std::uint64_t> close_failures{0};
};

// Bound outstanding asynchronous teardown states globally. On cancellation
// WinHTTP may still be writing the buffers or running callbacks after Close.
struct AsyncWinHttpState {
private:
    AsyncWinHttpState() = default;
public:
    static constexpr unsigned kMaxOutstanding = 32;
    static unsigned outstanding_count() noexcept { return outstanding.load(std::memory_order_acquire); }
private:
    inline static std::atomic<unsigned> outstanding{0};
public:
    AsyncHttpWait mailbox;
    std::wstring headers;
    std::string upload;
    std::array<char, 8192> read_buffer{};

    static std::shared_ptr<AsyncWinHttpState> create() {
        const unsigned previous = outstanding.fetch_add(1, std::memory_order_acq_rel);
        if (previous >= kMaxOutstanding) {
            outstanding.fetch_sub(1, std::memory_order_acq_rel);
            return {};
        }
        AsyncWinHttpState* raw = nullptr;
        try { raw = new AsyncWinHttpState; }
        catch (...) {
            outstanding.fetch_sub(1, std::memory_order_acq_rel);
            throw;
        }
        // shared_ptr's constructor deletes raw on control-block allocation
        // failure; its destructor then returns the admission slot exactly once.
        return std::shared_ptr<AsyncWinHttpState>(raw);
    }
    ~AsyncWinHttpState() noexcept {
        wipe_wstring(headers);
        wipe_string(upload);
        volatile char* p = read_buffer.data();
        for (std::size_t i = 0; i < read_buffer.size(); ++i) p[i] = '\0';
        outstanding.fetch_sub(1, std::memory_order_acq_rel);
    }
};

using CallbackOwner = std::shared_ptr<AsyncWinHttpState>;

inline void CALLBACK async_http_callback(HINTERNET, DWORD_PTR context, DWORD status,
                                         LPVOID information, DWORD length) noexcept {
    auto* owner = reinterpret_cast<CallbackOwner*>(context);
    if (owner == nullptr) return;
    // The final handle-closing notification cannot overlap any callback on
    // this handle. Release only this callback's reference; execute retains its own.
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        delete owner;
        return;
    }
    auto& state = **owner;
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        state.mailbox.complete({AsyncStage::Send, HttpError::None, 0});
        break;
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        state.mailbox.complete({AsyncStage::Headers, HttpError::None, 0});
        break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        state.mailbox.complete({AsyncStage::Read,
            ((information == state.read_buffer.data() || (length == 0 && information == nullptr))
             && length <= state.read_buffer.size())
                ? HttpError::None : HttpError::InvalidState, length});
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: {
        HttpError error = HttpError::NetworkError;
        if (information != nullptr && length == sizeof(WINHTTP_ASYNC_RESULT))
            error = winhttp_error(static_cast<const WINHTTP_ASYNC_RESULT*>(information)->dwError);
        state.mailbox.complete({AsyncStage::Send, error, 0});
        break;
    }
    default: break;
    }
}

// This narrow internal call boundary permits deterministic fault tests for
// synchronous API rejection while using real WinHTTP handles and callbacks.
// There is no runtime switch/provider override in the public transport.
struct NativeAsyncHttpCalls {
    void after_callback_registered() const noexcept {}
    BOOL send(HINTERNET request, LPCWSTR headers, DWORD header_length,
              LPVOID upload, DWORD upload_length, DWORD_PTR context) const noexcept {
        return WinHttpSendRequest(request, headers, header_length, upload,
                                  upload_length, upload_length, context);
    }
    BOOL receive(HINTERNET request) const noexcept {
        return WinHttpReceiveResponse(request, nullptr);
    }
};

// Request lifetime is owned by the invoking stack. The callback has no
// request/transport/token reference, only its separately retained state.
// All API calls and handle close occur on the invoking thread; callbacks only
// report completions. Tests exercise these same stages via a loopback fixture.
template <class Calls = NativeAsyncHttpCalls>
inline HttpResponse run_async_exchange(HINTERNET request,
                                       const std::shared_ptr<AsyncWinHttpState>& state,
                                       std::size_t max_response_bytes,
                                       const CancelToken& cancel,
                                       std::chrono::steady_clock::time_point deadline,
                                       const Calls& calls = Calls{}) {
    HttpResponse resp;
    auto fail = [&](HttpError error) {
        const auto stopped = check_abort(cancel, deadline);
        resp.set_error(stopped == HttpError::None ? error : stopped);
        return std::move(resp);
    };
    auto abort = [&] { return check_abort(cancel, deadline); };
    if (!request || !state || state->upload.empty() || state->upload.size() > kHardMaxRequestBytes ||
        max_response_bytes == 0 || max_response_bytes > kHardMaxResponseBytes)
        return fail(HttpError::InvalidState);
    if (const auto error = abort(); error != HttpError::None) return fail(error);

    // Set a non-null context before registering the closing callback. After
    // registration succeeds ownership of this reference belongs to WinHTTP.
    auto owner = std::make_unique<CallbackOwner>(state);
    DWORD_PTR ctx = reinterpret_cast<DWORD_PTR>(owner.get());
    if (!WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &ctx, sizeof(ctx)))
        return fail(HttpError::NetworkError);
    if (WinHttpSetStatusCallback(request, async_http_callback,
            WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0)
            == WINHTTP_INVALID_STATUS_CALLBACK)
        return fail(HttpError::NetworkError);
    owner.release();
    calls.after_callback_registered();
    if (const auto error = abort(); error != HttpError::None) return fail(error);

    const DWORD body_len = static_cast<DWORD>(state->upload.size());
    if (!calls.send(request, state->headers.c_str(),
                    static_cast<DWORD>(state->headers.size()), state->upload.data(),
                    body_len, ctx))
        return fail(winhttp_error(GetLastError()));
    auto complete = state->mailbox.wait(AsyncStage::Send, cancel, deadline);
    if (complete.error != HttpError::None) return fail(complete.error);
    // Headers have been consumed; no need to retain our credential copy.
    wipe_wstring(state->headers);
    if (const auto error = abort(); error != HttpError::None) return fail(error);
    if (!calls.receive(request)) return fail(winhttp_error(GetLastError()));
    complete = state->mailbox.wait(AsyncStage::Headers, cancel, deadline);
    if (complete.error != HttpError::None) return fail(complete.error);
    wipe_string(state->upload);

    if (const auto error = abort(); error != HttpError::None) return fail(error);
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        return fail(HttpError::NetworkError);
    if (status < 100U || status > 599U) return fail(HttpError::NetworkError);
    resp.http_status = static_cast<int>(status);
    const auto status_error = classify_http_status(resp.http_status);
    if (status_error != HttpError::None) return fail(status_error);

    for (;;) {
        if (const auto error = abort(); error != HttpError::None) return fail(error);
        // Read at most one byte beyond the remaining budget to distinguish
        // exact-length success from an oversized response without overallocating.
        const auto remaining = max_response_bytes - resp.body.size();
        const auto requested = static_cast<DWORD>(std::min(state->read_buffer.size(), remaining + 1));
        if (!WinHttpReadData(request, state->read_buffer.data(), requested, nullptr))
            return fail(winhttp_error(GetLastError()));
        complete = state->mailbox.wait(AsyncStage::Read, cancel, deadline);
        if (complete.error != HttpError::None) return fail(complete.error);
        if (complete.size > requested) return fail(HttpError::InvalidState);
        if (complete.size == 0) break;
        resp.bytes_received += complete.size;
        if (complete.size > remaining) return fail(HttpError::ResponseTooLarge);
        resp.body.append(state->read_buffer.data(), complete.size);
    }
    if (const auto error = abort(); error != HttpError::None) return fail(error);
    resp.set_error(HttpError::None);
    return resp;
}

}  // namespace detail
#endif

// Async WinHTTP adapter remains compile-time disabled until isolated Windows
// acceptance and a separate decision to permit a real provider connection.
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
        auto stopped = [&] {
            const auto error = detail::check_abort(cancel, req.deadline());
            if (error != HttpError::None) resp.set_error(error);
            return error != HttpError::None;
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

        detail::WinHttpHandle session(WinHttpOpen(
            L"HagemiIME-ProviderHttp/1.0",
            WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            WINHTTP_FLAG_ASYNC));
        if (!session) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        if (stopped()) return resp;
        const int tmo = static_cast<int>(req.timeout_ms());
        if (!WinHttpSetTimeouts(session.h, tmo, tmo, tmo, tmo)) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        if (stopped()) return resp;
        DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(session.h,
                              WINHTTP_OPTION_REDIRECT_POLICY,
                              &redirect_policy,
                              sizeof(redirect_policy))) {
            resp.set_error(HttpError::RedirectForbidden);
            return resp;
        }

        if (stopped()) return resp;
        std::wstring whost = to_wide(req.canonical_host());
        detail::WinHttpHandle connect(
            WinHttpConnect(session.h, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connect) {
            resp.set_error(HttpError::NetworkError);
            return resp;
        }

        if (stopped()) return resp;
        std::wstring wpath = to_wide(req.path());
        detail::WinHttpHandle request(WinHttpOpenRequest(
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

        if (stopped()) return resp;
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

        if (stopped()) return resp;
        auto state = detail::AsyncWinHttpState::create();
        if (!state) {
            resp.set_error(HttpError::InvalidState);
            return resp;
        }
        state->upload = req.body();
        auto& wheaders = state->headers;
        std::wstring wkey = to_wide(req.ephemeral_api_key());
        struct WideWiper {
            std::wstring& text;
            ~WideWiper() noexcept { detail::wipe_wstring(text); }
        } key_wiper{wkey};

        if (req.host() == ProviderHost::OpenAi)
            wheaders.append(L"Authorization: Bearer ");
        else
            wheaders.append(L"x-goog-api-key: ");
        wheaders.append(wkey);
        wheaders.append(L"\r\n");
        detail::wipe_wstring(wkey);

        for (const auto& h : req.headers()) {
            wheaders.append(to_wide(h.name));
            wheaders.append(L": ");
            wheaders.append(to_wide(h.value));
            wheaders.append(L"\r\n");
        }

        return detail::run_async_exchange(request.h, state, req.max_response_bytes(),
                                          cancel, req.deadline());
#endif
    }

private:
    // Keep live networking disabled even with the asynchronous candidate.
    // A separate reviewed activation must deliberately revise this capability.
    static constexpr bool kLiveBackendReviewed = false;
    bool allow_live_backend_ = false;
};

inline ProviderHttpClient make_disabled_winhttp_client() {
    return ProviderHttpClient(std::make_shared<WinHttpTransport>(false), HttpSecurityPolicy{});
}

}  // namespace hagemi::provider_http
