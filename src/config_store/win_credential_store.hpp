#pragma once

#include "config_store_types.hpp"

#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincred.h>
#endif

namespace hagemi::config_store {

// Windows Credential Manager implementation backed by wincred.h generic credentials:
//   - CredWriteW:  https://learn.microsoft.com/en-us/windows/win32/api/wincred/nf-wincred-credwritew
//   - Wincred.h:   https://learn.microsoft.com/en-us/windows/win32/api/wincred/
//   - CREDENTIALW: https://learn.microsoft.com/en-us/windows/win32/api/wincred/ns-wincred-credentialw
//   - SecureZero:  https://learn.microsoft.com/en-us/previous-versions/windows/desktop/legacy/aa366877(v=vs.85)
//
// Case-insensitivity note:
//   Microsoft documents CREDENTIALW.TargetName as case-insensitive. config_store_types.hpp
//   enforces strict lowercase [a-z0-9_-] / [a-z0-9._-] on both service and name so in-memory
//   and Windows backends agree identically with zero cross-case collisions.
//
// Security boundary (same Windows user account & Worker/UI separation):
//   - CRED_TYPE_GENERIC with CRED_PERSIST_LOCAL_MACHINE isolates entries from other OS user
//     accounts and avoids plaintext files on disk. However, ANY process running under the
//     SAME Windows user account can read/modify/delete entries in that user's vault.
//   - Settings UI MUST NOT hold or call IConfigStore directly; only the Worker holds
//     WinCredentialStore and exposes boolean-only IConfigStatusQuery results to UI.
//   - No method ever logs or prints credential values.
//
// On non-Windows platforms, every method returns StoreStatus::Unsupported without error.
class WinCredentialStore final : public IConfigStore {
public:
    WinCredentialStore() = default;

    ConfigOpResult write(const ConfigKey& key, const SecretBuffer& value) override {
        std::string target;
        if (!build_namespaced_target(key, target) || !is_valid_value(value)) {
            return {StoreStatus::InvalidInput, 0};
        }
#if defined(_WIN32)
        const std::wstring wtarget = ascii_to_wide(target);
        CREDENTIALW cred{};
        cred.Type = CRED_TYPE_GENERIC;
        cred.TargetName = const_cast<LPWSTR>(wtarget.c_str());
        cred.CredentialBlobSize = static_cast<DWORD>(value.size());
        cred.CredentialBlob = const_cast<LPBYTE>(value.data());
        cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
        if (!::CredWriteW(&cred, 0)) {
            return {StoreStatus::BackendError, static_cast<std::uint32_t>(::GetLastError())};
        }
        return {StoreStatus::Ok, 0};
#else
        return {StoreStatus::Unsupported, 0};
#endif
    }

    ConfigReadResult read(const ConfigKey& key) const override {
        ConfigReadResult res;
        std::string target;
        if (!build_namespaced_target(key, target)) {
            res.status = StoreStatus::InvalidInput;
            return res;
        }
#if defined(_WIN32)
        const std::wstring wtarget = ascii_to_wide(target);
        PCREDENTIALW raw_cred = nullptr;
        if (!::CredReadW(wtarget.c_str(), CRED_TYPE_GENERIC, 0, &raw_cred)) {
            const DWORD err = ::GetLastError();
            res.status = (err == ERROR_NOT_FOUND) ? StoreStatus::NotFound : StoreStatus::BackendError;
            res.os_error = static_cast<std::uint32_t>(err);
            return res;
        }
        CredHandleGuard guard(raw_cred);
        if (!is_valid_credential_record(guard.get())) {
            res.status = StoreStatus::BackendError;
            return res;
        }
        if (!SecretBuffer::try_from_bytes(guard.get()->CredentialBlob,
                                          guard.get()->CredentialBlobSize,
                                          res.value)) {
            res.status = StoreStatus::BackendError;
            return res;
        }
        res.status = StoreStatus::Ok;
        return res;
#else
        res.status = StoreStatus::Unsupported;
        return res;
#endif
    }

    ConfigOpResult remove(const ConfigKey& key) override {
        std::string target;
        if (!build_namespaced_target(key, target)) {
            return {StoreStatus::InvalidInput, 0};
        }
#if defined(_WIN32)
        const std::wstring wtarget = ascii_to_wide(target);
        if (!::CredDeleteW(wtarget.c_str(), CRED_TYPE_GENERIC, 0)) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_NOT_FOUND) {
                // Idempotent delete semantics.
                return {StoreStatus::Ok, 0};
            }
            return {StoreStatus::BackendError, static_cast<std::uint32_t>(err)};
        }
        return {StoreStatus::Ok, 0};
#else
        return {StoreStatus::Unsupported, 0};
#endif
    }

    // Upper-layer UI status check (called via Worker facade): validates structure, type,
    // length, and content format; never returns or exposes secret bytes.
    ConfigStatusResult query_status(const ConfigKey& key) const override {
        std::string target;
        if (!build_namespaced_target(key, target)) {
            return {StoreStatus::InvalidInput, false, 0};
        }
#if defined(_WIN32)
        const std::wstring wtarget = ascii_to_wide(target);
        PCREDENTIALW raw_cred = nullptr;
        if (!::CredReadW(wtarget.c_str(), CRED_TYPE_GENERIC, 0, &raw_cred)) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_NOT_FOUND) {
                return {StoreStatus::Ok, false, 0};
            }
            return {StoreStatus::BackendError, false, static_cast<std::uint32_t>(err)};
        }
        CredHandleGuard guard(raw_cred);
        if (!is_valid_credential_record(guard.get())) {
            return {StoreStatus::BackendError, false, 0};
        }
        return {StoreStatus::Ok, true, 0};
#else
        return {StoreStatus::Unsupported, false, 0};
#endif
    }

private:
#if defined(_WIN32)
    // RAII guard guaranteeing SecureZeroMemory + CredFree on ALL exit paths.
    class CredHandleGuard {
    public:
        explicit CredHandleGuard(PCREDENTIALW p) noexcept : ptr_(p) {}
        CredHandleGuard(const CredHandleGuard&) = delete;
        CredHandleGuard& operator=(const CredHandleGuard&) = delete;
        ~CredHandleGuard() {
            if (ptr_) {
                if (ptr_->CredentialBlob && ptr_->CredentialBlobSize > 0) {
                    ::SecureZeroMemory(ptr_->CredentialBlob, ptr_->CredentialBlobSize);
                }
                ::CredFree(ptr_);
                ptr_ = nullptr;
            }
        }
        PCREDENTIALW get() const noexcept { return ptr_; }
    private:
        PCREDENTIALW ptr_ = nullptr;
    };

    static bool is_valid_credential_record(const CREDENTIALW* pcred) {
        if (!pcred) return false;
        if (pcred->Type != CRED_TYPE_GENERIC) return false;
        if (!pcred->CredentialBlob || pcred->CredentialBlobSize == 0) return false;
        return is_valid_value_bytes(pcred->CredentialBlob, pcred->CredentialBlobSize);
    }

    static std::wstring ascii_to_wide(const std::string& ascii) {
        std::wstring out;
        out.reserve(ascii.size());
        for (unsigned char c : ascii) {
            out.push_back(static_cast<wchar_t>(c));
        }
        return out;
    }
#endif
};

} // namespace hagemi::config_store
