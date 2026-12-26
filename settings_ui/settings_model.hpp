#pragma once

#include "settings_theme.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace hagemi::settings_ui {

// Standalone mock settings model strictly isolated under settings_ui/.
//
// Integration points (Phase 2, NOT coupled at compile time in this subtask):
//   - src/ai_worker/feature_flags.hpp:
//       enable_ai_suggest   -> FeatureFlags::enable_cloud_ai
//       enable_mic_asr      -> FeatureFlags::enable_mic
//       enable_live_mode    -> FeatureFlags::enable_live
//       enable_agent_write  -> FeatureFlags::enable_agent_write
//       max_context_chars   -> FeatureFlags::max_context_chars
//   - src/ai_worker/credential_store.hpp:
//       api_key_configured  -> CredentialStore::has_secret(provider_key_name)
//       (NEVER reads/stores/displays plaintext API keys in this UI model!)
struct SettingsConfig {
    // 1. Basic input settings (offline, mock-only in standalone UI)
    int candidate_page_size = 5;            // Allowed range: [3, 9]
    bool default_english_mode = false;      // Default Chinese input mode
    bool chinese_punctuation = true;        // Full-width punctuation toggle
    bool fuzzy_pinyin = false;              // Fuzzy pinyin placeholder toggle
    ThemeMode theme_mode = ThemeMode::Light;

    // 2. AI suggestion & model config (ALL cloud features OFF by default)
    bool enable_ai_suggest = false;
    std::string model_provider = "mock_local"; // mock_local | openai_compat | gemini_api
    std::string model_name = "mock-suggest-v1";
    bool api_key_configured = false;        // Status-only: "已设置" or "未设置"
    int max_context_chars = 64;             // Allowed range: [0, 256]

    // 3. Voice & Agent permissions (ALL OFF / fail-closed by default)
    bool enable_mic_asr = false;
    bool enable_live_mode = false;
    bool enable_agent_read = true;          // Read-only agent mode allowed by default
    bool enable_agent_write = false;        // Write/side-effect OFF by default
    bool agent_confirm_every_action = true; // ALWAYS forced true
};

struct ValidationReport {
    bool modified_by_clamp = false;
    std::vector<std::string> warnings;
};

inline std::string api_key_status_label_zh(const SettingsConfig& cfg) {
    return cfg.api_key_configured ? "已设置" : "未设置";
}

inline std::string trim_copy(const std::string& s) {
    const auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return "";
    }
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

inline bool is_allowed_provider(const std::string& provider) {
    return provider == "mock_local" || provider == "openai_compat" || provider == "gemini_api";
}

// Strict single-line whitelist for model_name:
//   - ASCII length 1..128
//   - Allowed chars ONLY: [A-Za-z0-9._:/-]
//   - Forbids newlines, control chars, whitespace, '=', quotes, etc.
inline bool is_valid_model_name(const std::string& name) {
    if (name.empty() || name.size() > 128) {
        return false;
    }
    for (unsigned char c : name) {
        const bool ok =
            (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == ':' || c == '/' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline bool is_permission_or_sensitive_key(const std::string& key) {
    return key == "enable_ai_suggest" ||
           key == "enable_mic_asr" ||
           key == "enable_live_mode" ||
           key == "enable_agent_read" ||
           key == "enable_agent_write" ||
           key == "agent_confirm_every_action" ||
           key == "api_key_configured" ||
           key == "model_provider" ||
           key == "model_name" ||
           key == "max_context_chars";
}

// Clamps bounds and enforces fail-closed consistency invariants.
inline ValidationReport validate_and_normalize(SettingsConfig& cfg) {
    ValidationReport report;

    if (cfg.candidate_page_size < 3 || cfg.candidate_page_size > 9) {
        cfg.candidate_page_size = std::clamp(cfg.candidate_page_size, 3, 9);
        report.modified_by_clamp = true;
        report.warnings.push_back("candidate_page_size_clamped_to_3_9");
    }

    if (cfg.max_context_chars < 0 || cfg.max_context_chars > 256) {
        cfg.max_context_chars = std::clamp(cfg.max_context_chars, 0, 256);
        report.modified_by_clamp = true;
        report.warnings.push_back("max_context_chars_clamped_to_0_256");
    }

    if (!is_allowed_provider(cfg.model_provider)) {
        cfg.model_provider = "mock_local";
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
        report.modified_by_clamp = true;
        report.warnings.push_back("unknown_provider_reset_and_ai_disabled");
    }

    if (!is_valid_model_name(cfg.model_name)) {
        cfg.model_name = "mock-suggest-v1";
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
        report.modified_by_clamp = true;
        report.warnings.push_back("invalid_model_name_reset_and_ai_disabled");
    }

    // Fail-closed: Live mode requires AI suggest (cloud capability) to be enabled.
    if (cfg.enable_live_mode && !cfg.enable_ai_suggest) {
        cfg.enable_live_mode = false;
        report.modified_by_clamp = true;
        report.warnings.push_back("live_mode_requires_ai_suggest");
    }

    // Fail-closed: Non-mock cloud providers require api_key_configured == true.
    if (cfg.enable_ai_suggest && cfg.model_provider != "mock_local" && !cfg.api_key_configured) {
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
        report.modified_by_clamp = true;
        report.warnings.push_back("cloud_provider_requires_api_key_status");
    }

    // Fail-closed: Always require per-action confirmation.
    if (!cfg.agent_confirm_every_action) {
        cfg.agent_confirm_every_action = true;
        report.modified_by_clamp = true;
        report.warnings.push_back("agent_confirm_forced_true");
    }

    return report;
}

// Always normalizes & validates at serialization entry to prevent newline/key injection.
inline std::string serialize_mock_config(const SettingsConfig& input_cfg) {
    SettingsConfig cfg = input_cfg;
    (void)validate_and_normalize(cfg);
    std::ostringstream oss;
    oss << "# Hagemi IME standalone mock settings (NO real credentials stored)\n"
        << "candidate_page_size=" << cfg.candidate_page_size << "\n"
        << "default_english_mode=" << (cfg.default_english_mode ? "1" : "0") << "\n"
        << "chinese_punctuation=" << (cfg.chinese_punctuation ? "1" : "0") << "\n"
        << "fuzzy_pinyin=" << (cfg.fuzzy_pinyin ? "1" : "0") << "\n"
        << "theme_mode=" << (cfg.theme_mode == ThemeMode::Dark ? "dark" : "light") << "\n"
        << "enable_ai_suggest=" << (cfg.enable_ai_suggest ? "1" : "0") << "\n"
        << "model_provider=" << cfg.model_provider << "\n"
        << "model_name=" << cfg.model_name << "\n"
        << "api_key_configured=" << (cfg.api_key_configured ? "1" : "0") << "\n"
        << "max_context_chars=" << cfg.max_context_chars << "\n"
        << "enable_mic_asr=" << (cfg.enable_mic_asr ? "1" : "0") << "\n"
        << "enable_live_mode=" << (cfg.enable_live_mode ? "1" : "0") << "\n"
        << "enable_agent_read=" << (cfg.enable_agent_read ? "1" : "0") << "\n"
        << "enable_agent_write=" << (cfg.enable_agent_write ? "1" : "0") << "\n"
        << "agent_confirm_every_action=" << (cfg.agent_confirm_every_action ? "1" : "0") << "\n";
    return oss.str();
}

inline bool parse_bool_strict(const std::string& val, bool fail_closed_default, bool& valid_out) {
    if (val == "1" || val == "true" || val == "TRUE") {
        valid_out = true;
        return true;
    }
    if (val == "0" || val == "false" || val == "FALSE") {
        valid_out = true;
        return false;
    }
    valid_out = false;
    return fail_closed_default;
}

inline int parse_int_safe(const std::string& val, int fallback) {
    try {
        std::size_t idx = 0;
        const int parsed = std::stoi(val, &idx);
        return (idx == val.size()) ? parsed : fallback;
    } catch (...) {
        return fallback;
    }
}

inline void reset_key_to_safe_default(const std::string& k, SettingsConfig& cfg) {
    if (k == "enable_ai_suggest") {
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
    } else if (k == "enable_mic_asr") {
        cfg.enable_mic_asr = false;
    } else if (k == "enable_live_mode") {
        cfg.enable_live_mode = false;
    } else if (k == "enable_agent_read") {
        cfg.enable_agent_read = true;
    } else if (k == "enable_agent_write") {
        cfg.enable_agent_write = false;
    } else if (k == "agent_confirm_every_action") {
        cfg.agent_confirm_every_action = true;
    } else if (k == "api_key_configured") {
        cfg.api_key_configured = false;
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
    } else if (k == "model_provider") {
        cfg.model_provider = "mock_local";
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
    } else if (k == "max_context_chars") {
        cfg.max_context_chars = 0;
    } else if (k == "model_name") {
        cfg.model_name = "mock-suggest-v1";
        cfg.enable_ai_suggest = false;
        cfg.enable_live_mode = false;
    }
}

inline ValidationReport deserialize_mock_config(const std::string& content, SettingsConfig& out_cfg) {
    SettingsConfig cfg;
    ValidationReport report;
    std::unordered_set<std::string> seen_keys;
    std::unordered_set<std::string> poisoned_keys;

    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        // Strip trailing CR if CRLF
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty() || trimmed[0] == '#') {
            continue;
        }
        const auto eq = trimmed.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string k = trim_copy(trimmed.substr(0, eq));
        const std::string v = trim_copy(trimmed.substr(eq + 1));

        // Explicitly ignore any plaintext secret fields if accidentally placed in mock file.
        if (k == "api_key" || k == "secret" || k == "token") {
            report.modified_by_clamp = true;
            report.warnings.push_back("plaintext_secret_key_ignored");
            continue;
        }

        // Duplicate permission/sensitive keys fail closed immediately.
        if (!seen_keys.insert(k).second && is_permission_or_sensitive_key(k)) {
            poisoned_keys.insert(k);
            reset_key_to_safe_default(k, cfg);
            report.modified_by_clamp = true;
            report.warnings.push_back("duplicate_permission_key_reset_safe:" + k);
            continue;
        }
        if (poisoned_keys.count(k) > 0) {
            continue;
        }

        bool bvalid = false;
        if (k == "candidate_page_size") {
            cfg.candidate_page_size = parse_int_safe(v, cfg.candidate_page_size);
        } else if (k == "default_english_mode") {
            cfg.default_english_mode = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "chinese_punctuation") {
            cfg.chinese_punctuation = parse_bool_strict(v, true, bvalid);
            if (!bvalid) { report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "fuzzy_pinyin") {
            cfg.fuzzy_pinyin = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "theme_mode") {
            cfg.theme_mode = (v == "dark") ? ThemeMode::Dark : ThemeMode::Light;
        } else if (k == "enable_ai_suggest") {
            cfg.enable_ai_suggest = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "model_provider") {
            if (!is_allowed_provider(v)) {
                poisoned_keys.insert(k);
                reset_key_to_safe_default(k, cfg);
                report.modified_by_clamp = true;
                report.warnings.push_back("unknown_provider_in_file");
            } else {
                cfg.model_provider = v;
            }
        } else if (k == "model_name") {
            if (!is_valid_model_name(v)) {
                poisoned_keys.insert(k);
                reset_key_to_safe_default(k, cfg);
                report.modified_by_clamp = true;
                report.warnings.push_back("invalid_model_name_in_file");
            } else {
                cfg.model_name = v;
            }
        } else if (k == "api_key_configured") {
            cfg.api_key_configured = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "max_context_chars") {
            const int parsed = parse_int_safe(v, -1);
            if (parsed < 0 || parsed > 256) {
                poisoned_keys.insert(k);
                reset_key_to_safe_default(k, cfg);
                report.modified_by_clamp = true;
                report.warnings.push_back("invalid_context_limit_reset_to_zero");
            } else {
                cfg.max_context_chars = parsed;
            }
        } else if (k == "enable_mic_asr") {
            cfg.enable_mic_asr = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "enable_live_mode") {
            cfg.enable_live_mode = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "enable_agent_read") {
            cfg.enable_agent_read = parse_bool_strict(v, true, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "enable_agent_write") {
            cfg.enable_agent_write = parse_bool_strict(v, false, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        } else if (k == "agent_confirm_every_action") {
            cfg.agent_confirm_every_action = parse_bool_strict(v, true, bvalid);
            if (!bvalid) { poisoned_keys.insert(k); reset_key_to_safe_default(k, cfg); report.modified_by_clamp = true; report.warnings.push_back("invalid_bool:" + k); }
        }
    }

    // Re-apply poisoned invariants in case subsequent lines attempted to override.
    for (const auto& pk : poisoned_keys) {
        reset_key_to_safe_default(pk, cfg);
    }

    ValidationReport norm = validate_and_normalize(cfg);
    if (norm.modified_by_clamp) {
        report.modified_by_clamp = true;
        report.warnings.insert(report.warnings.end(), norm.warnings.begin(), norm.warnings.end());
    }
    out_cfg = cfg;
    return report;
}

inline bool save_mock_config_to_file(const std::string& path, const SettingsConfig& cfg) {
    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }
    ofs << serialize_mock_config(cfg);
    ofs.flush();
    if (!ofs.good()) return false;
    ofs.close();
    return !ofs.fail();
}

inline ValidationReport load_mock_config_from_file(const std::string& path, SettingsConfig& out_cfg) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        out_cfg = SettingsConfig{};
        return {false, {"mock_config_not_found_using_defaults"}};
    }
    // Avoid partial/oversized input and default-deny on incomplete reads.
    constexpr std::size_t kMaxConfigBytes = 4096;
    std::array<char, kMaxConfigBytes + 1> buffer{};
    ifs.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = ifs.gcount();
    if (ifs.bad() || !ifs.eof() || count > static_cast<std::streamsize>(kMaxConfigBytes)) {
        out_cfg = SettingsConfig{};
        return {true, {"mock_config_read_failed_or_oversized_using_defaults"}};
    }
    return deserialize_mock_config(std::string(buffer.data(), static_cast<std::size_t>(count)), out_cfg);
}

} // namespace hagemi::settings_ui