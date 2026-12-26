#pragma once

#include <optional>
#include <string>
#include <unordered_map>

namespace hagemi::ai {

// Abstract interface for retrieving API keys from the OS credential store
// (e.g., Windows Credential Manager / macOS Keychain / libsecret).
// Real API keys must NEVER be hardcoded or committed in source control or logs.
class CredentialStore {
public:
    virtual ~CredentialStore() = default;
    virtual std::optional<std::string> get_secret(const std::string& key_name) const = 0;
    virtual bool has_secret(const std::string& key_name) const = 0;
};

// Safe in-memory mock credential store for offline tests (holds zero real keys).
class MockCredentialStore final : public CredentialStore {
public:
    void set_test_placeholder(const std::string& key_name, const std::string& value) {
        secrets_[key_name] = value;
    }

    std::optional<std::string> get_secret(const std::string& key_name) const override {
        const auto it = secrets_.find(key_name);
        if (it == secrets_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    bool has_secret(const std::string& key_name) const override {
        return secrets_.find(key_name) != secrets_.end();
    }

private:
    std::unordered_map<std::string, std::string> secrets_;
};

#ifdef _WIN32
// Skeleton placeholder for Windows Credential Manager (CredReadW).
// Intentionally unimplemented with live credentials in Phase 1.
class WindowsCredentialStoreStub final : public CredentialStore {
public:
    std::optional<std::string> get_secret(const std::string& /*key_name*/) const override {
        return std::nullopt;
    }

    bool has_secret(const std::string& /*key_name*/) const override {
        return false;
    }
};
#endif

} // namespace hagemi::ai
