#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace hagemi::app_settings {

inline constexpr std::uint32_t kSchemaVersion = 1U;
inline constexpr std::size_t kMaxFileBytes = 4096U;
inline constexpr std::size_t kMaxLineBytes = 512U;
inline constexpr std::size_t kMaxModelIdLen = 128U;
inline constexpr std::size_t kMaxContextChars = 128U;

enum class ProviderChoice {
    MockLocal = 0,
    OpenAiCompat = 1,
    GeminiApi = 2,
};

inline bool is_valid_provider(ProviderChoice p) noexcept {
    return p == ProviderChoice::MockLocal || p == ProviderChoice::OpenAiCompat ||
           p == ProviderChoice::GeminiApi;
}

inline const char* provider_to_string(ProviderChoice p) noexcept {
    switch (p) {
        case ProviderChoice::MockLocal: return "mock_local";
        case ProviderChoice::OpenAiCompat: return "openai_compat";
        case ProviderChoice::GeminiApi: return "gemini_api";
    }
    return "invalid";
}

inline bool parse_provider(const std::string& raw, ProviderChoice& out) noexcept {
    if (raw == "mock_local") {
        out = ProviderChoice::MockLocal;
        return true;
    }
    if (raw == "openai_compat") {
        out = ProviderChoice::OpenAiCompat;
        return true;
    }
    if (raw == "gemini_api") {
        out = ProviderChoice::GeminiApi;
        return true;
    }
    return false;
}

enum class SettingsStatus {
    Ok = 0,
    MissingFile,
    FileTooLarge,
    ShortRead,
    MalformedFormat,
    UnsupportedVersion,
    UnknownField,
    DuplicateField,
    InvalidValue,
    PathRejected,
    IoError,
    AtomicReplaceFailed,
    InternalError,
};

inline const char* settings_status_name(SettingsStatus s) noexcept {
    switch (s) {
        case SettingsStatus::Ok: return "ok";
        case SettingsStatus::MissingFile: return "missing_file";
        case SettingsStatus::FileTooLarge: return "file_too_large";
        case SettingsStatus::ShortRead: return "short_read";
        case SettingsStatus::MalformedFormat: return "malformed_format";
        case SettingsStatus::UnsupportedVersion: return "unsupported_version";
        case SettingsStatus::UnknownField: return "unknown_field";
        case SettingsStatus::DuplicateField: return "duplicate_field";
        case SettingsStatus::InvalidValue: return "invalid_value";
        case SettingsStatus::PathRejected: return "path_rejected";
        case SettingsStatus::IoError: return "io_error";
        case SettingsStatus::AtomicReplaceFailed: return "atomic_replace_failed";
        case SettingsStatus::InternalError: return "internal_error";
    }
    return "unknown";
}

// Non-secret application settings contract.
// Deliberately EXCLUDES api_key, api_key_configured, endpoint/URL, and user text.
struct AppSettings {
    std::uint32_t schema_version = kSchemaVersion;
    bool ai_features_enabled = false;
    bool cloud_calls_enabled = false;
    bool include_context = false;
    bool voice_input_enabled = false;
    bool live_companion_enabled = false;
    bool screen_capture_enabled = false;
    bool doc_capture_enabled = false;
    ProviderChoice provider = ProviderChoice::MockLocal;
    std::string model_id;
    std::size_t max_context_chars = 0U;

    static AppSettings safe_defaults() noexcept {
        return AppSettings{};
    }

    bool operator==(const AppSettings& rhs) const noexcept {
        return schema_version == rhs.schema_version &&
               ai_features_enabled == rhs.ai_features_enabled &&
               cloud_calls_enabled == rhs.cloud_calls_enabled &&
               include_context == rhs.include_context &&
               voice_input_enabled == rhs.voice_input_enabled &&
               live_companion_enabled == rhs.live_companion_enabled &&
               screen_capture_enabled == rhs.screen_capture_enabled &&
               doc_capture_enabled == rhs.doc_capture_enabled &&
               provider == rhs.provider &&
               model_id == rhs.model_id &&
               max_context_chars == rhs.max_context_chars;
    }

    bool operator!=(const AppSettings& rhs) const noexcept {
        return !(*this == rhs);
    }

    // Effective gated permissions (all require explicit master switch ON).
    bool effective_cloud_calls() const noexcept {
        return ai_features_enabled && cloud_calls_enabled &&
               provider != ProviderChoice::MockLocal && !model_id.empty();
    }

    bool effective_include_context() const noexcept {
        return effective_cloud_calls() && include_context && max_context_chars > 0U;
    }

    bool effective_voice_input() const noexcept {
        return ai_features_enabled && voice_input_enabled;
    }

    bool effective_live_companion() const noexcept {
        return effective_cloud_calls() && live_companion_enabled;
    }

    bool effective_screen_capture() const noexcept {
        return ai_features_enabled && screen_capture_enabled;
    }

    bool effective_doc_capture() const noexcept {
        return ai_features_enabled && doc_capture_enabled;
    }
};

struct SettingsResult {
    SettingsStatus status = SettingsStatus::Ok;
    AppSettings settings = AppSettings::safe_defaults();
    // Fixed static error category only (never echoes raw input or file contents).
    std::string error_category = "ok";

    bool ok() const noexcept { return status == SettingsStatus::Ok; }

    static SettingsResult failure(SettingsStatus s) {
        SettingsResult r;
        r.status = s;
        r.settings = AppSettings::safe_defaults();
        r.error_category = settings_status_name(s);
        return r;
    }

    static SettingsResult success(AppSettings s) {
        SettingsResult r;
        r.status = SettingsStatus::Ok;
        r.settings = std::move(s);
        r.error_category = settings_status_name(SettingsStatus::Ok);
        return r;
    }
};

// Matches provider_wire identifier contract without hardcoding model names.
inline bool is_valid_model_id_for_provider(ProviderChoice provider,
                                           const std::string& model_id) noexcept {
    if (model_id.empty()) {
        return true;  // Empty model_id is allowed when features are OFF / unconfigured.
    }
    if (model_id.size() > kMaxModelIdLen) {
        return false;
    }
    if (model_id.find("..") != std::string::npos || model_id[0] == '.') {
        return false;
    }

    if (provider == ProviderChoice::GeminiApi) {
        static constexpr const char kPrefix[] = "models/";
        static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1U;
        std::size_t start = 0U;
        if (model_id.compare(0U, kPrefixLen, kPrefix) == 0) {
            start = kPrefixLen;
        }
        if (start >= model_id.size() || model_id[start] == '.') {
            return false;
        }
        for (std::size_t i = start; i < model_id.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(model_id[i]);
            const bool ok = (c >= 'a' && c <= 'z') ||
                            (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') ||
                            c == '.' || c == '_' || c == '-';
            if (!ok) {
                return false;
            }
        }
        return true;
    }

    for (unsigned char c : model_id) {
        const bool ok = (c >= 'a' && c <= 'z') ||
                        (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == ':' || c == '/' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline SettingsStatus validate_settings(const AppSettings& s) noexcept {
    if (s.schema_version != kSchemaVersion) {
        return SettingsStatus::UnsupportedVersion;
    }
    if (!is_valid_provider(s.provider)) {
        return SettingsStatus::InvalidValue;
    }
    if (!is_valid_model_id_for_provider(s.provider, s.model_id)) {
        return SettingsStatus::InvalidValue;
    }
    if (s.cloud_calls_enabled &&
        (s.provider == ProviderChoice::MockLocal || s.model_id.empty())) {
        return SettingsStatus::InvalidValue;
    }
    if (s.max_context_chars > kMaxContextChars) {
        return SettingsStatus::InvalidValue;
    }
    return SettingsStatus::Ok;
}

}  // namespace hagemi::app_settings
