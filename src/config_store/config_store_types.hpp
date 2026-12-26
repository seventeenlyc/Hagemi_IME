#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace hagemi::config_store {

enum class StoreStatus {
    Ok,
    NotFound,
    InvalidInput,
    BackendError,
    Unsupported,
};

inline const char* store_status_name(StoreStatus status) {
    switch (status) {
        case StoreStatus::Ok: return "ok";
        case StoreStatus::NotFound: return "not_found";
        case StoreStatus::InvalidInput: return "invalid_input";
        case StoreStatus::BackendError: return "backend_error";
        case StoreStatus::Unsupported: return "unsupported";
    }
    return "unknown";
}

struct StoreLimits {
    // Fixed dedicated namespace prefix. Callers cannot escape this namespace.
    static constexpr const char* kNamespacePrefix = "hagemi_ime/v1/";
    static constexpr std::size_t kMinSegmentLen = 1;
    static constexpr std::size_t kMaxServiceLen = 32;
    static constexpr std::size_t kMaxNameLen = 64;
    static constexpr std::size_t kMinValueBytes = 1;
    // Strictly below Windows CRED_MAX_CREDENTIAL_BLOB_SIZE (2560 bytes).
    static constexpr std::size_t kMaxValueBytes = 2048;
};

// Best-effort compiler-safe memory wipe (avoids dead-store elimination).
inline void secure_wipe_bytes(void* ptr, std::size_t len) {
    if (!ptr || len == 0) {
        return;
    }
#if defined(_WIN32)
    ::SecureZeroMemory(ptr, len);
#else
    volatile unsigned char* p = static_cast<volatile unsigned char*>(ptr);
    for (std::size_t i = 0; i < len; ++i) {
        p[i] = 0u;
    }
#endif
}

inline bool is_valid_value_bytes(const std::uint8_t* ptr, std::size_t len) {
    if (!ptr || len < StoreLimits::kMinValueBytes || len > StoreLimits::kMaxValueBytes) {
        return false;
    }
    for (std::size_t i = 0; i < len; ++i) {
        const unsigned char c = ptr[i];
        // Allow only printable ASCII without whitespace for provider tokens in the worker boundary.
        if (c < 0x21u || c > 0x7Eu) {
            return false;
        }
    }
    return true;
}

// Non-copyable, move-only RAII buffer for sensitive config values.
// Minimizes accidental copies, bounds input BEFORE allocating, and wipes memory on clear()/destruction.
class SecretBuffer {
public:
    SecretBuffer() = default;

    SecretBuffer(const SecretBuffer&) = delete;
    SecretBuffer& operator=(const SecretBuffer&) = delete;

    SecretBuffer(SecretBuffer&& other) noexcept : data_(std::move(other.data_)) {
        other.clear();
    }

    SecretBuffer& operator=(SecretBuffer&& other) noexcept {
        if (this != &other) {
            clear();
            data_ = std::move(other.data_);
            other.clear();
        }
        return *this;
    }

    ~SecretBuffer() { clear(); }

    // Checks null pointer and [kMinValueBytes, kMaxValueBytes] BEFORE allocating.
    // Returns false and leaves out_buf empty if input is null or out of bounds.
    static bool try_from_bytes(const std::uint8_t* ptr, std::size_t len, SecretBuffer& out_buf) {
        if (!ptr || len < StoreLimits::kMinValueBytes || len > StoreLimits::kMaxValueBytes) {
            out_buf.clear();
            return false;
        }
        // The pointer may refer to out_buf's own bytes. Copy into a fresh
        // bounded buffer before wiping the old one; no invalidated reads.
        try {
            SecretBuffer replacement;
            replacement.data_.assign(ptr, ptr + len);
            out_buf = std::move(replacement);
            return true;
        } catch (...) {
            out_buf.clear();
            return false;
        }
    }

    static bool try_from_string(const std::string& s, SecretBuffer& out_buf) {
        return try_from_bytes(reinterpret_cast<const std::uint8_t*>(s.data()), s.size(), out_buf);
    }

    // Convenience factories that enforce the same pre-allocation bounds (return empty on invalid input).
    static SecretBuffer from_bytes(const std::uint8_t* ptr, std::size_t len) {
        SecretBuffer buf;
        (void)try_from_bytes(ptr, len, buf);
        return buf;
    }

    static SecretBuffer from_string(const std::string& s) {
        SecretBuffer buf;
        (void)try_from_string(s, buf);
        return buf;
    }

    void clear() {
        if (!data_.empty()) {
            secure_wipe_bytes(data_.data(), data_.size());
            data_.clear();
        }
    }

    bool empty() const noexcept { return data_.empty(); }
    std::size_t size() const noexcept { return data_.size(); }
    const std::uint8_t* data() const noexcept { return data_.data(); }

    // Null-safe constant-time-style comparison. Never dereferences nullptr.
    bool equals_bytes(const std::uint8_t* ptr, std::size_t len) const noexcept {
        if (!ptr) {
            return len == 0 && data_.empty();
        }
        if (data_.size() != len) {
            return false;
        }
        if (len == 0) {
            return true;
        }
        unsigned char diff = 0u;
        for (std::size_t i = 0; i < len; ++i) {
            diff |= static_cast<unsigned char>(data_[i] ^ ptr[i]);
        }
        return diff == 0u;
    }

    bool equals_string(const std::string& s) const noexcept {
        return equals_bytes(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
    }

private:
    std::vector<std::uint8_t> data_;
};

// Logical key scoped to a single service inside the fixed application namespace.
// Strict lowercase on both fields to match Windows CREDENTIALW case-insensitive TargetName semantics:
// https://learn.microsoft.com/en-us/windows/win32/api/wincred/ns-wincred-credentialw
struct ConfigKey {
    std::string service; // [a-z0-9_-]{1,32} (lowercase only)
    std::string name;    // [a-z0-9._-]{1,64} (lowercase only)
};

// Upper-layer UI status query result. NEVER contains or exposes the actual value.
struct ConfigStatusResult {
    StoreStatus status = StoreStatus::Ok;
    bool configured = false;
    std::uint32_t os_error = 0;
};

// Lower-layer Worker read result.
struct ConfigReadResult {
    StoreStatus status = StoreStatus::Ok;
    SecretBuffer value;
    std::uint32_t os_error = 0;
};

// Write / remove result.
struct ConfigOpResult {
    StoreStatus status = StoreStatus::Ok;
    std::uint32_t os_error = 0;
};

// Upper-layer Settings UI interface: exposed ONLY by Worker facade, strictly boolean presence.
class IConfigStatusQuery {
public:
    virtual ~IConfigStatusQuery() = default;
    virtual ConfigStatusResult query_status(const ConfigKey& key) const = 0;
};

// Lower-layer Worker interface: full CRUD within fixed application namespace.
// Settings UI MUST NOT hold or call IConfigStore directly.
class IConfigStore : public IConfigStatusQuery {
public:
    ~IConfigStore() override = default;

    // Overwrites any existing value under the key (explicit overwrite semantics).
    virtual ConfigOpResult write(const ConfigKey& key, const SecretBuffer& value) = 0;

    // Reads the value into a move-only SecretBuffer. Returns NotFound when absent.
    virtual ConfigReadResult read(const ConfigKey& key) const = 0;

    // Idempotent delete: returns Ok whether the entry existed or was already absent.
    virtual ConfigOpResult remove(const ConfigKey& key) = 0;
};

// --- Validation & namespace helpers ---

inline bool is_valid_service_segment(const std::string& s) {
    if (s.size() < StoreLimits::kMinSegmentLen || s.size() > StoreLimits::kMaxServiceLen) {
        return false;
    }
    for (unsigned char c : s) {
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

// Strict lowercase name whitelist (matches Windows CREDENTIALW TargetName case-insensitivity).
inline bool is_valid_name_segment(const std::string& s) {
    if (s.size() < StoreLimits::kMinSegmentLen || s.size() > StoreLimits::kMaxNameLen) {
        return false;
    }
    if (s == "." || s == "..") {
        return false;
    }
    for (unsigned char c : s) {
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline bool build_namespaced_target(const ConfigKey& key, std::string& out_target) {
    out_target.clear();
    if (!is_valid_service_segment(key.service) || !is_valid_name_segment(key.name)) {
        return false;
    }
    const std::string prefix(StoreLimits::kNamespacePrefix);
    out_target.reserve(prefix.size() + key.service.size() + 1 + key.name.size());
    out_target.append(prefix);
    out_target.append(key.service);
    out_target.push_back('/');
    out_target.append(key.name);
    return true;
}

inline bool is_valid_value(const SecretBuffer& value) {
    return is_valid_value_bytes(value.data(), value.size());
}

// Pure helper for validating the Windows isolated live-test environment gate.
// Returns:
//   - "skip"    when flag != "1"
//   - "allow"   when flag == "1" AND all 3 hosted GitHub Actions CI conditions match
//   - "reject"  when flag == "1" AND any CI condition is missing or mismatched
inline const char* evaluate_win_live_test_gate(const char* flag_val,
                                               const char* gh_actions,
                                               const char* runner_env,
                                               const char* gh_repo) {
    const std::string flag = flag_val ? flag_val : "";
    if (flag != "1") {
        return "skip";
    }
    const std::string actions = gh_actions ? gh_actions : "";
    const std::string runner = runner_env ? runner_env : "";
    const std::string repo = gh_repo ? gh_repo : "";
    if (actions == "true" &&
        runner == "github-hosted" &&
        repo == "seventeenlyc/Hagemi_IME") {
        return "allow";
    }
    return "reject";
}

} // namespace hagemi::config_store
