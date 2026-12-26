#pragma once

#include "app_settings_types.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>

namespace hagemi::app_settings {

namespace detail {

inline bool parse_strict_bool(const std::string& raw, bool& out) noexcept {
    if (raw == "true") {
        out = true;
        return true;
    }
    if (raw == "false") {
        out = false;
        return true;
    }
    return false;
}

inline bool parse_strict_uint64(const std::string& raw, std::uint64_t& out) noexcept {
    if (raw.empty() || raw.size() > 20U) {
        return false;
    }
    std::uint64_t val = 0U;
    for (unsigned char c : raw) {
        if (c < '0' || c > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (val > (UINT64_MAX - digit) / 10U) {
            return false;
        }
        val = val * 10U + digit;
    }
    out = val;
    return true;
}

inline bool contains_control_chars(const std::string& s) noexcept {
    for (unsigned char c : s) {
        if (c < 0x20U || c == 0x7FU) {
            return true;
        }
    }
    return false;
}

}  // namespace detail

inline bool encode_settings(const AppSettings& s, std::string& out_text, SettingsStatus* err_out = nullptr) {
    const SettingsStatus vs = validate_settings(s);
    if (vs != SettingsStatus::Ok) {
        out_text.clear();
        if (err_out != nullptr) {
            *err_out = vs;
        }
        return false;
    }

    auto bstr = [](bool v) -> const char* { return v ? "true" : "false"; };

    std::string buf;
    buf.reserve(512U);
    buf += "schema_version=" + std::to_string(s.schema_version) + "\n";
    buf += std::string("ai_features_enabled=") + bstr(s.ai_features_enabled) + "\n";
    buf += std::string("cloud_calls_enabled=") + bstr(s.cloud_calls_enabled) + "\n";
    buf += std::string("include_context=") + bstr(s.include_context) + "\n";
    buf += std::string("voice_input_enabled=") + bstr(s.voice_input_enabled) + "\n";
    buf += std::string("live_companion_enabled=") + bstr(s.live_companion_enabled) + "\n";
    buf += std::string("screen_capture_enabled=") + bstr(s.screen_capture_enabled) + "\n";
    buf += std::string("doc_capture_enabled=") + bstr(s.doc_capture_enabled) + "\n";
    buf += std::string("provider=") + provider_to_string(s.provider) + "\n";
    buf += "model=" + s.model_id + "\n";
    buf += "max_context_chars=" + std::to_string(s.max_context_chars) + "\n";

    if (buf.size() > kMaxFileBytes) {
        out_text.clear();
        if (err_out != nullptr) {
            *err_out = SettingsStatus::FileTooLarge;
        }
        return false;
    }

    out_text = std::move(buf);
    if (err_out != nullptr) {
        *err_out = SettingsStatus::Ok;
    }
    return true;
}

// Strict versioned decoder for key=value\n format.
// On ANY error (missing/unknown/duplicate field, truncation, oversize, bad value,
// unsupported version), returns safe all-OFF defaults and a fixed error category.
inline SettingsResult decode_settings(const std::string& text) {
    if (text.empty()) {
        return SettingsResult::failure(SettingsStatus::MalformedFormat);
    }
    if (text.size() > kMaxFileBytes) {
        return SettingsResult::failure(SettingsStatus::FileTooLarge);
    }

    static constexpr std::size_t kExpectedFieldCount = 11U;
    std::unordered_set<std::string> seen_keys;
    AppSettings parsed = AppSettings::safe_defaults();

    std::size_t pos = 0U;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            // Require trailing newline to detect truncated writes reliably.
            return SettingsResult::failure(SettingsStatus::MalformedFormat);
        }
        const std::size_t line_len = nl - pos;
        if (line_len == 0U || line_len > kMaxLineBytes) {
            return SettingsResult::failure(SettingsStatus::MalformedFormat);
        }
        const std::string line = text.substr(pos, line_len);
        pos = nl + 1U;

        if (detail::contains_control_chars(line)) {
            return SettingsResult::failure(SettingsStatus::MalformedFormat);
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0U) {
            return SettingsResult::failure(SettingsStatus::MalformedFormat);
        }
        const std::string key = line.substr(0U, eq);
        const std::string val = line.substr(eq + 1U);

        if (!seen_keys.insert(key).second) {
            return SettingsResult::failure(SettingsStatus::DuplicateField);
        }

        if (key == "schema_version") {
            std::uint64_t ver = 0U;
            if (!detail::parse_strict_uint64(val, ver)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
            if (ver != kSchemaVersion) {
                return SettingsResult::failure(SettingsStatus::UnsupportedVersion);
            }
            parsed.schema_version = static_cast<std::uint32_t>(ver);
        } else if (key == "ai_features_enabled") {
            if (!detail::parse_strict_bool(val, parsed.ai_features_enabled)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "cloud_calls_enabled") {
            if (!detail::parse_strict_bool(val, parsed.cloud_calls_enabled)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "include_context") {
            if (!detail::parse_strict_bool(val, parsed.include_context)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "voice_input_enabled") {
            if (!detail::parse_strict_bool(val, parsed.voice_input_enabled)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "live_companion_enabled") {
            if (!detail::parse_strict_bool(val, parsed.live_companion_enabled)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "screen_capture_enabled") {
            if (!detail::parse_strict_bool(val, parsed.screen_capture_enabled)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "doc_capture_enabled") {
            if (!detail::parse_strict_bool(val, parsed.doc_capture_enabled)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "provider") {
            if (!parse_provider(val, parsed.provider)) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
        } else if (key == "model") {
            parsed.model_id = val;
        } else if (key == "max_context_chars") {
            std::uint64_t mc = 0U;
            if (!detail::parse_strict_uint64(val, mc) || mc > kMaxContextChars) {
                return SettingsResult::failure(SettingsStatus::InvalidValue);
            }
            parsed.max_context_chars = static_cast<std::size_t>(mc);
        } else {
            // Strictly reject any non-whitelist field (including secrets, endpoints, etc.).
            return SettingsResult::failure(SettingsStatus::UnknownField);
        }
    }

    if (seen_keys.size() != kExpectedFieldCount) {
        return SettingsResult::failure(SettingsStatus::MalformedFormat);
    }

    const SettingsStatus vs = validate_settings(parsed);
    if (vs != SettingsStatus::Ok) {
        return SettingsResult::failure(vs);
    }

    return SettingsResult::success(std::move(parsed));
}

}  // namespace hagemi::app_settings