#pragma once

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hagemi::ime_settings {

inline constexpr std::uint32_t kImeSettingsSchemaVersion = 1U;
inline constexpr std::size_t kMaxSettingsFileBytes = 64U * 1024U;
inline constexpr std::size_t kMaxLineBytes = 1024U;
inline constexpr std::size_t kMaxImportedDicts = 32U;
inline constexpr std::size_t kMaxCustomPhrases = 4096U;
inline constexpr std::size_t kMaxImportedEntriesPerDict = 100000U;
inline constexpr std::size_t kMaxTotalImportedEntries = 250000U;
inline constexpr std::size_t kMaxImportFileBytes = 32U * 1024U * 1024U;

inline constexpr std::uint32_t kMinPageSize = 5U;
inline constexpr std::uint32_t kMaxPageSize = 9U;
inline constexpr std::uint32_t kMinFontPoint = 11U;
inline constexpr std::uint32_t kMaxFontPoint = 22U;
inline constexpr std::uint32_t kMaxCornerRadius = 16U;

enum class ShiftAction {
    CommitCode = 0,   // Uppercase/raw ASCII code committed directly
    CommitText = 1,   // Commit top Chinese candidate and switch to ASCII
    InlineAscii = 2,  // Enter inline ASCII mode
    Clear = 3,        // Clear composition and switch to ASCII
    Noop = 4,         // Disable Shift switching
};

inline bool is_valid_shift_action(ShiftAction a) noexcept {
    const auto v = static_cast<int>(a);
    return v >= 0 && v <= 4;
}

inline const char* shift_action_to_rime(ShiftAction a) noexcept {
    switch (a) {
        case ShiftAction::CommitCode: return "commit_code";
        case ShiftAction::CommitText: return "commit_text";
        case ShiftAction::InlineAscii: return "inline_ascii";
        case ShiftAction::Clear: return "clear";
        case ShiftAction::Noop: return "noop";
    }
    return "commit_code";
}

inline bool parse_shift_action(const std::string& s, ShiftAction& out) noexcept {
    if (s == "commit_code") { out = ShiftAction::CommitCode; return true; }
    if (s == "commit_text") { out = ShiftAction::CommitText; return true; }
    if (s == "inline_ascii") { out = ShiftAction::InlineAscii; return true; }
    if (s == "clear") { out = ShiftAction::Clear; return true; }
    if (s == "noop") { out = ShiftAction::Noop; return true; }
    return false;
}

enum class CandidateTheme {
    FluentAuto = 0,        // Windows 11 Fluent light/dark following system
    FluentLight = 1,       // Fixed Fluent Light
    FluentDark = 2,        // Fixed Fluent Dark
    HagemiPurpleLight = 3, // Hagemi Purple Light
    HagemiPurpleDark = 4,  // Hagemi Purple Dark
};

inline bool is_valid_theme(CandidateTheme t) noexcept {
    const auto v = static_cast<int>(t);
    return v >= 0 && v <= 4;
}

inline const char* theme_to_string(CandidateTheme t) noexcept {
    switch (t) {
        case CandidateTheme::FluentAuto: return "fluent_auto";
        case CandidateTheme::FluentLight: return "fluent_light";
        case CandidateTheme::FluentDark: return "fluent_dark";
        case CandidateTheme::HagemiPurpleLight: return "hagemi_purple_light";
        case CandidateTheme::HagemiPurpleDark: return "hagemi_purple_dark";
    }
    return "fluent_auto";
}

inline bool parse_theme(const std::string& s, CandidateTheme& out) noexcept {
    if (s == "fluent_auto") { out = CandidateTheme::FluentAuto; return true; }
    if (s == "fluent_light") { out = CandidateTheme::FluentLight; return true; }
    if (s == "fluent_dark") { out = CandidateTheme::FluentDark; return true; }
    if (s == "hagemi_purple_light") { out = CandidateTheme::HagemiPurpleLight; return true; }
    if (s == "hagemi_purple_dark") { out = CandidateTheme::HagemiPurpleDark; return true; }
    return false;
}

enum class DictSourceFormat {
    RimeDictYaml = 0,
    SogouScel = 1,
    TextTsv = 2,
    CustomPhraseText = 3,
};

inline const char* dict_format_to_string(DictSourceFormat f) noexcept {
    switch (f) {
        case DictSourceFormat::RimeDictYaml: return "rime_yaml";
        case DictSourceFormat::SogouScel: return "sogou_scel";
        case DictSourceFormat::TextTsv: return "text_tsv";
        case DictSourceFormat::CustomPhraseText: return "phrase_txt";
    }
    return "text_tsv";
}

inline bool parse_dict_format(const std::string& s, DictSourceFormat& out) noexcept {
    if (s == "rime_yaml") { out = DictSourceFormat::RimeDictYaml; return true; }
    if (s == "sogou_scel") { out = DictSourceFormat::SogouScel; return true; }
    if (s == "text_tsv") { out = DictSourceFormat::TextTsv; return true; }
    if (s == "phrase_txt") { out = DictSourceFormat::CustomPhraseText; return true; }
    return false;
}

struct ImportedDictRecord {
    std::string id;            // Safe ASCII identifier [a-z0-9_]{1,48}
    std::string display_name;  // Human-readable name (UTF-8, no control chars)
    DictSourceFormat format = DictSourceFormat::TextTsv;
    std::size_t entry_count = 0U;
    bool enabled = true;

    bool operator==(const ImportedDictRecord& rhs) const noexcept {
        return id == rhs.id && display_name == rhs.display_name &&
               format == rhs.format && entry_count == rhs.entry_count &&
               enabled == rhs.enabled;
    }
};

struct CustomPhraseEntry {
    std::string code;          // Trigger ASCII code [a-z0-9_-]{1,32}
    std::string text;          // Phrase text (UTF-8, non-empty, <= 256 bytes, no control/tab)
    std::uint32_t weight = 100U;

    bool operator==(const CustomPhraseEntry& rhs) const noexcept {
        return code == rhs.code && text == rhs.text && weight == rhs.weight;
    }
};

struct AiFeaturePlaceholder {
    const char* id;
    const char* title_zh;
    const char* description_zh;
    const char* badge_zh;
    bool implemented = false;
};

inline constexpr std::size_t kAiPlaceholderCount = 6U;

inline const std::array<AiFeaturePlaceholder, kAiPlaceholderCount>& get_ai_feature_placeholders() noexcept {
    static constexpr std::array<AiFeaturePlaceholder, kAiPlaceholderCount> kItems = {{
        {"ai_candidate_assist", "候选栏 AI 续写与智能联想",
         "根据当前输入自动提供润色、续写与更自然表达建议（本地隔离 Worker，不阻塞打字）",
         "规划中 · 暂未实现", false},
        {"ai_sentence_rewrite", "长句语义纠偏与润色",
         "识别同音别字与语病，提供一键替换候选（需显式开启并授权）",
         "规划中 · 暂未实现", false},
        {"ai_translate", "快捷中英互译",
         "在输入过程中即时翻译短语或句子，方便跨语言沟通与写代码",
         "规划中 · 暂未实现", false},
        {"ai_voice_asr", "语音输入 (ASR)",
         "通过受控麦克风租约进行语音转文字与标点整理",
         "规划中 · 暂未实现", false},
        {"ai_live_companion", "Live 实时陪伴与屏幕感知",
         "按次审批的桌面陪伴交互，默认严格关闭",
         "规划中 · 暂未实现", false},
        {"ai_doc_context", "上下文感知与隐私门禁",
         "密码框与未知窗口默认拒绝读取，仅在明确授权的应用中提供上下文辅助",
         "规划中 · 暂未实现", false},
    }};
    return kItems;
}

// Complete non-secret IME user settings (strictly separates real Rime/Weasel settings
// from unimplemented AI placeholders; never stores API keys or endpoints).
struct ImeSettings {
    std::uint32_t schema_version = kImeSettingsSchemaVersion;

    // 1. General input
    bool default_ascii_mode = false;
    bool default_full_shape = false;
    bool default_ascii_punct = false;
    ShiftAction shift_l_action = ShiftAction::CommitCode;
    ShiftAction shift_r_action = ShiftAction::CommitCode;
    bool enable_user_dict = true;
    bool enable_completion = true;
    bool contextual_suggestions = true;
    bool enable_english_fallback = true;

    // 2. Smart correction & fuzzy pinyin (defaults to verified `smart` profile)
    bool enable_smart_correction = true;
    bool fuzzy_enabled = false;
    bool fuzzy_zh_z = true;
    bool fuzzy_ch_c = true;
    bool fuzzy_sh_s = true;
    bool fuzzy_en_eng = true;
    bool fuzzy_in_ing = true;
    bool fuzzy_an_ang = true;
    bool fuzzy_n_l = false;
    bool fuzzy_f_h = false;
    bool fuzzy_r_l = false;
    bool fuzzy_ian_iang = false;
    bool fuzzy_uan_uang = false;
    bool fuzzy_phrase_only_strict = false;

    // 3. Appearance & candidate window
    CandidateTheme theme = CandidateTheme::FluentAuto;
    bool horizontal_candidates = true;
    std::uint32_t page_size = 9U;
    std::string font_face = "Microsoft YaHei UI";
    std::uint32_t font_point = 14U;
    std::uint32_t corner_radius = 8U;
    bool inline_preedit = true;
    bool paging_on_scroll = true;
    bool display_tray_icon = false;

    // 4. Shortcuts & phrases
    bool paging_minus_equal = true;
    bool paging_comma_period = true;
    bool paging_brackets = true;
    bool enable_custom_phrases = true;

    // 5. Managed imported dictionaries
    std::vector<ImportedDictRecord> imported_dicts;

    // 6. AI preview preferences (strictly locked OFF / not implemented in this milestone)
    bool ai_preview_master_enabled = false;

    static ImeSettings defaults() {
        return ImeSettings{};
    }

    bool operator==(const ImeSettings& rhs) const noexcept {
        return schema_version == rhs.schema_version &&
               default_ascii_mode == rhs.default_ascii_mode &&
               default_full_shape == rhs.default_full_shape &&
               default_ascii_punct == rhs.default_ascii_punct &&
               shift_l_action == rhs.shift_l_action &&
               shift_r_action == rhs.shift_r_action &&
               enable_user_dict == rhs.enable_user_dict &&
               enable_completion == rhs.enable_completion &&
               contextual_suggestions == rhs.contextual_suggestions &&
               enable_english_fallback == rhs.enable_english_fallback &&
               enable_smart_correction == rhs.enable_smart_correction &&
               fuzzy_enabled == rhs.fuzzy_enabled &&
               fuzzy_zh_z == rhs.fuzzy_zh_z &&
               fuzzy_ch_c == rhs.fuzzy_ch_c &&
               fuzzy_sh_s == rhs.fuzzy_sh_s &&
               fuzzy_en_eng == rhs.fuzzy_en_eng &&
               fuzzy_in_ing == rhs.fuzzy_in_ing &&
               fuzzy_an_ang == rhs.fuzzy_an_ang &&
               fuzzy_n_l == rhs.fuzzy_n_l &&
               fuzzy_f_h == rhs.fuzzy_f_h &&
               fuzzy_r_l == rhs.fuzzy_r_l &&
               fuzzy_ian_iang == rhs.fuzzy_ian_iang &&
               fuzzy_uan_uang == rhs.fuzzy_uan_uang &&
               fuzzy_phrase_only_strict == rhs.fuzzy_phrase_only_strict &&
               theme == rhs.theme &&
               horizontal_candidates == rhs.horizontal_candidates &&
               page_size == rhs.page_size &&
               font_face == rhs.font_face &&
               font_point == rhs.font_point &&
               corner_radius == rhs.corner_radius &&
               inline_preedit == rhs.inline_preedit &&
               paging_on_scroll == rhs.paging_on_scroll &&
               display_tray_icon == rhs.display_tray_icon &&
               paging_minus_equal == rhs.paging_minus_equal &&
               paging_comma_period == rhs.paging_comma_period &&
               paging_brackets == rhs.paging_brackets &&
               enable_custom_phrases == rhs.enable_custom_phrases &&
               imported_dicts == rhs.imported_dicts &&
               ai_preview_master_enabled == rhs.ai_preview_master_enabled;
    }

    bool operator!=(const ImeSettings& rhs) const noexcept {
        return !(*this == rhs);
    }
};

enum class ImeSettingsStatus {
    Ok = 0,
    MissingFile,
    FileTooLarge,
    MalformedFormat,
    UnsupportedVersion,
    UnknownField,
    DuplicateField,
    InvalidValue,
    PathRejected,
    IoError,
    LimitExceeded,
};

inline const char* status_name(ImeSettingsStatus s) noexcept {
    switch (s) {
        case ImeSettingsStatus::Ok: return "ok";
        case ImeSettingsStatus::MissingFile: return "missing_file";
        case ImeSettingsStatus::FileTooLarge: return "file_too_large";
        case ImeSettingsStatus::MalformedFormat: return "malformed_format";
        case ImeSettingsStatus::UnsupportedVersion: return "unsupported_version";
        case ImeSettingsStatus::UnknownField: return "unknown_field";
        case ImeSettingsStatus::DuplicateField: return "duplicate_field";
        case ImeSettingsStatus::InvalidValue: return "invalid_value";
        case ImeSettingsStatus::PathRejected: return "path_rejected";
        case ImeSettingsStatus::IoError: return "io_error";
        case ImeSettingsStatus::LimitExceeded: return "limit_exceeded";
    }
    return "unknown";
}

inline bool is_safe_single_line_utf8(const std::string& s, std::size_t max_bytes) noexcept {
    if (s.empty() || s.size() > max_bytes) return false;
    for (unsigned char c : s) {
        if (c < 0x20U || c == 0x7FU) return false;
    }
    return true;
}

inline bool is_safe_font_face(const std::string& s) noexcept {
    if (!is_safe_single_line_utf8(s, 96U)) return false;
    for (unsigned char c : s) {
        if (c == '"' || c == '\'' || c == '\\' || c == ':' || c == '#' || c == '\t') {
            return false;
        }
    }
    return true;
}

inline bool is_safe_dict_id(const std::string& s) noexcept {
    if (s.empty() || s.size() > 48U) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

inline bool is_safe_dict_display_name(const std::string& s) noexcept {
    if (!is_safe_single_line_utf8(s, 128U)) return false;
    for (unsigned char c : s) {
        if (c == '\t' || c == '|' || c == '"' || c == '\\') return false;
    }
    return true;
}

inline bool is_safe_phrase_code(const std::string& s) noexcept {
    if (s.empty() || s.size() > 32U) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

inline bool is_safe_phrase_text(const std::string& s) noexcept {
    if (!is_safe_single_line_utf8(s, 256U)) return false;
    for (unsigned char c : s) {
        if (c == '\t') return false;
    }
    return true;
}

inline ImeSettingsStatus validate_ime_settings(const ImeSettings& s) noexcept {
    if (s.schema_version != kImeSettingsSchemaVersion) {
        return ImeSettingsStatus::UnsupportedVersion;
    }
    if (!is_valid_shift_action(s.shift_l_action) || !is_valid_shift_action(s.shift_r_action)) {
        return ImeSettingsStatus::InvalidValue;
    }
    if (!is_valid_theme(s.theme)) {
        return ImeSettingsStatus::InvalidValue;
    }
    if (s.page_size < kMinPageSize || s.page_size > kMaxPageSize) {
        return ImeSettingsStatus::InvalidValue;
    }
    if (s.font_point < kMinFontPoint || s.font_point > kMaxFontPoint) {
        return ImeSettingsStatus::InvalidValue;
    }
    if (s.corner_radius > kMaxCornerRadius) {
        return ImeSettingsStatus::InvalidValue;
    }
    if (!is_safe_font_face(s.font_face)) {
        return ImeSettingsStatus::InvalidValue;
    }
    if (s.imported_dicts.size() > kMaxImportedDicts) {
        return ImeSettingsStatus::LimitExceeded;
    }
    if (s.ai_preview_master_enabled) {
        // AI features are explicitly preview-only and locked OFF in this phase.
        return ImeSettingsStatus::InvalidValue;
    }
    for (std::size_t i = 0; i < s.imported_dicts.size(); ++i) {
        const auto& rec = s.imported_dicts[i];
        if (!is_safe_dict_id(rec.id) || !is_safe_dict_display_name(rec.display_name) ||
            rec.entry_count > kMaxImportedEntriesPerDict) {
            return ImeSettingsStatus::InvalidValue;
        }
        for (std::size_t j = i + 1; j < s.imported_dicts.size(); ++j) {
            if (s.imported_dicts[j].id == rec.id) {
                return ImeSettingsStatus::DuplicateField;
            }
        }
    }
    return ImeSettingsStatus::Ok;
}

}  // namespace hagemi::ime_settings
