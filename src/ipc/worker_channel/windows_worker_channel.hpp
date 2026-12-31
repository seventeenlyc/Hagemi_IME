#pragma once

// Isolated native transport for an already trusted Worker/broker peer.
// No provider, credential, settings path or focus authority is inferred from
// a pipe name, message or even the current-user DACL. The caller must hold the
// exact live process handle obtained from its validated peer launch/discovery.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hagemi::ipc::worker_channel {
inline constexpr DWORD kMaxMessageBytes = 4096;
inline constexpr DWORD kMaxOperationMs = 5000;

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE value) noexcept : value_(value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { reset(); value_ = std::exchange(other.value_, nullptr); }
        return *this;
    }
    ~Handle() { reset(); }
    void reset() noexcept { if (*this) CloseHandle(value_); value_ = nullptr; }
    explicit operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const noexcept { return value_; }
private:
    HANDLE value_ = nullptr;
};

struct LocalScope {
    std::wstring sid;
    DWORD session = 0;
};

inline bool process_scope(HANDLE process, LocalScope& scope) {
    scope = {};
    if (!process) return false;
    HANDLE raw = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    DWORD size = 0;
    (void)GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0 || size > 65536) return false;
    std::vector<BYTE> buffer(size);
    if (!GetTokenInformation(token.get(), TokenUser, buffer.data(), size, &size)) return false;
    auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
    if (!IsValidSid(user->User.Sid)) return false;
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid)) return false;
    try { scope.sid = sid; } catch (...) { LocalFree(sid); throw; }
    LocalFree(sid);
    DWORD session = 0, actual = 0;
    if (!GetTokenInformation(token.get(), TokenSessionId, &session, sizeof(session), &actual) ||
        actual != sizeof(session)) { scope = {}; return false; }
    scope.session = session;
    return !scope.sid.empty();
}

inline std::wstring scope_prefix(const LocalScope& scope) {
    if (scope.sid.empty()) return {};
    return L"\\\\.\\pipe\\HagemiIME.Worker.v1." + scope.sid + L".s" +
        std::to_wstring(scope.session) + L".";
}

inline bool valid_address(std::wstring_view address, const LocalScope& scope) {
    const auto prefix = scope_prefix(scope);
    if (prefix.empty() || address.size() != prefix.size() + 32 ||
        address.substr(0, prefix.size()) != prefix) return false;
    for (const auto c : address.substr(prefix.size()))
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
    return true;
}

inline std::wstring new_address() {
    LocalScope scope;
    if (!process_scope(GetCurrentProcess(), scope)) return {};
    std::array<UCHAR, 16> entropy{};
    if (BCryptGenRandom(nullptr, entropy.data(), static_cast<ULONG>(entropy.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    auto name = scope_prefix(scope);
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (auto c : entropy) { name += hex[c >> 4]; name += hex[c & 15]; }
    return name;
}

// Bind the connection to a trusted process HANDLE, not a PID claimed in any
// message. Checking it is still alive before and after querying its token
// prevents an exited handle/PID reuse from being treated as a live peer.
inline bool matches_peer(HANDLE pipe, bool server_side, HANDLE expected_process) {
    if (!expected_process || WaitForSingleObject(expected_process, 0) != WAIT_TIMEOUT) return false;
    ULONG pid = 0, session_id = 0;
    const BOOL got_pid = server_side ? GetNamedPipeClientProcessId(pipe, &pid)
                                    : GetNamedPipeServerProcessId(pipe, &pid);
    const BOOL got_session = server_side ? GetNamedPipeClientSessionId(pipe, &session_id)
                                        : GetNamedPipeServerSessionId(pipe, &session_id);
    if (!got_pid || !got_session || pid == 0 || GetProcessId(expected_process) != pid) return false;
    LocalScope local, peer;
    if (!process_scope(GetCurrentProcess(), local) || !process_scope(expected_process, peer)) return false;
    return local.sid == peer.sid && local.session == peer.session && local.session == session_id &&
        WaitForSingleObject(expected_process, 0) == WAIT_TIMEOUT;
}

// The first/sole local instance refuses remote peers and uses a protected DACL
// with only the current user's SID. Authentication also requires the live peer
// process handle and session; same-user arbitrary programs cannot satisfy the
// exact-handle check. Same-SID local denial of service is not preventable.
inline Handle create_server(const std::wstring& address) {
    LocalScope scope;
    if (!process_scope(GetCurrentProcess(), scope) || !valid_address(address, scope)) return {};
    const auto sddl = L"D:P(A;;GA;;;" + scope.sid + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) return {};
    SECURITY_ATTRIBUTES attrs{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    Handle pipe(CreateNamedPipeW(address.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
        FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
        PIPE_REJECT_REMOTE_CLIENTS, 1, kMaxMessageBytes, kMaxMessageBytes, 0, &attrs));
    LocalFree(descriptor);
    return pipe;
}

inline bool valid_timeout(DWORD timeout_ms) noexcept {
    return timeout_ms > 0 && timeout_ms <= kMaxOperationMs;
}

// These calls run on a broker/worker thread, never a TSF event/UI thread.
// After a timeout cancel the particular I/O and drain its completion before
// destroying the OVERLAPPED storage; Windows cancellation completion itself
// is not a hard wall-clock guarantee.
inline bool finish_io(HANDLE pipe, OVERLAPPED& overlapped, DWORD timeout_ms, DWORD& transferred,
                      bool* timed_out = nullptr) {
    if (timed_out) *timed_out = false;
    const DWORD waited = WaitForSingleObject(overlapped.hEvent, timeout_ms);
    if (waited == WAIT_OBJECT_0)
        return GetOverlappedResult(pipe, &overlapped, &transferred, FALSE) != FALSE;
    const DWORD error = waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    if (timed_out) *timed_out = waited == WAIT_TIMEOUT;
    (void)CancelIoEx(pipe, &overlapped);
    (void)GetOverlappedResult(pipe, &overlapped, &transferred, TRUE);
    SetLastError(error);
    return false;
}

enum class AcceptStatus { Invalid, IoFailed, TimedOut, PeerRejected, Authenticated };
enum class ConnectStatus { Invalid, IoFailed, PeerRejected, Authenticated };
enum class ReadStatus { Invalid, PeerRejected, IoFailed, TimedOut, Oversized, Delivered };

inline Handle duplicate_peer_handle(HANDLE expected) {
    HANDLE duplicate = nullptr;
    if (!expected || !DuplicateHandle(GetCurrentProcess(), expected, GetCurrentProcess(),
            &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) return {};
    return Handle(duplicate);
}

class AuthenticatedChannel {
public:
    AuthenticatedChannel() = default;
    AuthenticatedChannel(AuthenticatedChannel&&) noexcept = default;
    AuthenticatedChannel& operator=(AuthenticatedChannel&&) noexcept = default;
    explicit operator bool() const noexcept { return static_cast<bool>(pipe_); }
    void close() noexcept { pipe_.reset(); peer_.reset(); }
    bool write(std::string_view bytes, DWORD timeout_ms);
    bool read(std::string& bytes, DWORD timeout_ms, ReadStatus* status = nullptr);

private:
    AuthenticatedChannel(Handle pipe, Handle peer, bool server_side) noexcept
        : pipe_(std::move(pipe)), peer_(std::move(peer)), server_side_(server_side) {}
    bool verify_peer() {
        try {
            if (pipe_ && peer_ && matches_peer(pipe_.get(), server_side_, peer_.get())) return true;
        } catch (...) {}
        close();
        return false;
    }
    Handle pipe_, peer_;
    bool server_side_ = false;
    friend AuthenticatedChannel accept_peer(Handle&, HANDLE, DWORD, AcceptStatus&);
    friend AuthenticatedChannel connect_peer(const std::wstring&, HANDLE, ConnectStatus*);
};

inline AuthenticatedChannel accept_peer(Handle& server, HANDLE expected_process, DWORD timeout_ms,
                                        AcceptStatus& status) {
    status = AcceptStatus::Invalid;
    if (!server || !valid_timeout(timeout_ms)) return {};
    auto peer = duplicate_peer_handle(expected_process);
    if (!peer) { server.reset(); status = AcceptStatus::PeerRejected; return {}; }
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) { server.reset(); status = AcceptStatus::IoFailed; return {}; }
    OVERLAPPED ov{}; ov.hEvent = event.get();
    DWORD ignored = 0;
    if (!ConnectNamedPipe(server.get(), &ov)) {
        const auto error = GetLastError();
        bool timed_out = false;
        if (error != ERROR_PIPE_CONNECTED &&
            (error != ERROR_IO_PENDING || !finish_io(server.get(), ov, timeout_ms, ignored, &timed_out))) {
            server.reset();
            status = timed_out ? AcceptStatus::TimedOut : AcceptStatus::IoFailed;
            return {};
        }
    }
    if (!matches_peer(server.get(), true, peer.get())) {
        server.reset(); status = AcceptStatus::PeerRejected; return {};
    }
    status = AcceptStatus::Authenticated;
    return AuthenticatedChannel(std::move(server), std::move(peer), true);
}

// Fail promptly rather than waiting on a potentially squatted pipe. The caller
// may retry with a bounded backoff. No messages are sent before authentication.
inline AuthenticatedChannel connect_peer(const std::wstring& address, HANDLE expected_process,
                                          ConnectStatus* status = nullptr) {
    if (status) *status = ConnectStatus::Invalid;
    LocalScope scope;
    if (!process_scope(GetCurrentProcess(), scope) || !valid_address(address, scope)) return {};
    auto peer = duplicate_peer_handle(expected_process);
    if (!peer) { if (status) *status = ConnectStatus::PeerRejected; return {}; }
    Handle pipe(CreateFileW(address.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (!pipe) { if (status) *status = ConnectStatus::IoFailed; return {}; }
    if (!matches_peer(pipe.get(), false, peer.get())) {
        if (status) *status = ConnectStatus::PeerRejected;
        return {};
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(pipe.get(), &mode, nullptr, nullptr)) {
        if (status) *status = ConnectStatus::IoFailed;
        return {};
    }
    if (status) *status = ConnectStatus::Authenticated;
    return AuthenticatedChannel(std::move(pipe), std::move(peer), false);
}

// Exactly one bounded message; a large/malformed frame or I/O failure closes
// the channel instead of consuming a truncated message or reusing the stream.
inline bool AuthenticatedChannel::write(std::string_view bytes, DWORD timeout_ms) {
    auto& pipe = pipe_;
    if (!pipe || !valid_timeout(timeout_ms) || bytes.empty() || bytes.size() > kMaxMessageBytes)
        return false;
    if (!verify_peer()) return false;
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) { close(); return false; }
    OVERLAPPED ov{}; ov.hEvent = event.get();
    DWORD transferred = 0;
    if (!WriteFile(pipe.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &transferred, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING ||
            !finish_io(pipe.get(), ov, timeout_ms, transferred)) { close(); return false; }
    } else if (!GetOverlappedResult(pipe.get(), &ov, &transferred, FALSE)) { close(); return false; }
    if (transferred != bytes.size()) { close(); return false; }
    return true;
}

inline bool AuthenticatedChannel::read(std::string& bytes, DWORD timeout_ms, ReadStatus* status) {
    bytes.clear();
    if (status) *status = ReadStatus::Invalid;
    if (!pipe_ || !valid_timeout(timeout_ms)) return false;
    if (!verify_peer()) { if (status) *status = ReadStatus::PeerRejected; return false; }
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) { if (status) *status = ReadStatus::IoFailed; close(); return false; }
    std::array<char, kMaxMessageBytes> buffer{};
    OVERLAPPED ov{}; ov.hEvent = event.get();
    DWORD transferred = 0;
    bool delivered = false, timed_out = false;
    if (ReadFile(pipe_.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &transferred, &ov))
        delivered = GetOverlappedResult(pipe_.get(), &ov, &transferred, FALSE) != FALSE;
    else if (GetLastError() == ERROR_IO_PENDING)
        delivered = finish_io(pipe_.get(), ov, timeout_ms, transferred, &timed_out);
    if (!delivered) {
        const auto error = GetLastError();
        if (status) *status = timed_out ? ReadStatus::TimedOut :
            (error == ERROR_MORE_DATA ? ReadStatus::Oversized : ReadStatus::IoFailed);
        close();
        return false;
    }
    if (transferred == 0 || transferred > buffer.size()) {
        if (status) *status = ReadStatus::IoFailed;
        close();
        return false;
    }
    if (!verify_peer()) { if (status) *status = ReadStatus::PeerRejected; return false; }
    try { bytes.assign(buffer.data(), transferred); }
    catch (...) { if (status) *status = ReadStatus::IoFailed; close(); return false; }
    if (status) *status = ReadStatus::Delivered;
    return true;
}
} // namespace hagemi::ipc::worker_channel
#endif
